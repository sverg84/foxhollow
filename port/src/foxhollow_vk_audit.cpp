#include "foxhollow_vk_audit.hpp"

#include "audit_mirror.h"
#include "audit_primary.h"
#include "oracle_rays.h"

#include <cstdio>
#include <cstring>

namespace foxhollow::vk {
namespace {
constexpr uint32_t ValueBinding = 0;
constexpr uint32_t ColorBinding = 1;
constexpr uint32_t SkyBinding = 2;
constexpr uint32_t BindingCount = 3;
constexpr uint32_t GroupSize = 8;

bool check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] audit %s %d\n", call, result);
    return false;
  }
  return true;
}

uint32_t shader_index(uint32_t kind) {
  return kind == static_cast<uint32_t>(AuditKind::Primary) ? 1 : kind > static_cast<uint32_t>(AuditKind::Primary) ? 2 : 0;
}

void wait_memory(const FrameContext& context, VkPipelineStageFlags2 from, VkAccessFlags2 wrote, VkPipelineStageFlags2 to,
                 VkAccessFlags2 reads) {
  const VkMemoryBarrier2 memory{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = from,
                                .srcAccessMask = wrote,
                                .dstStageMask = to,
                                .dstAccessMask = reads};
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &memory};
  context.device.CmdPipelineBarrier2(context.commands, &dependency);
}
} // namespace

AuditPass::AuditPass(const Device& device, const MaskPass& masks) : m_device(device), m_masks(masks) {
  m_ready = create_pipelines();
}

AuditPass::~AuditPass() {
  for (const auto pipeline : m_pipelines) {
    m_device.DestroyPipeline(m_device.handle, pipeline, nullptr);
  }
  m_device.DestroyPipelineLayout(m_device.handle, m_layout, nullptr);
  m_device.DestroyDescriptorPool(m_device.handle, m_pool, nullptr);
  m_device.DestroyDescriptorSetLayout(m_device.handle, m_setLayout, nullptr);
}

bool AuditPass::create_pipelines() {
  constexpr std::array Types{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
  std::array<VkDescriptorSetLayoutBinding, BindingCount> bindings{};
  std::array<VkDescriptorPoolSize, BindingCount> sizes{};
  for (uint32_t i = 0; i < BindingCount; ++i) {
    bindings[i] = {.binding = i,
                   .descriptorType = Types[i],
                   .descriptorCount = 1,
                   .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    sizes[i] = {Types[i], FrameSlots};
  }
  const VkDescriptorSetLayoutCreateInfo setInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                .bindingCount = BindingCount,
                                                .pBindings = bindings.data()};
  const VkDescriptorPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                            .maxSets = FrameSlots,
                                            .poolSizeCount = BindingCount,
                                            .pPoolSizes = sizes.data()};
  if (!check(m_device.CreateDescriptorSetLayout(m_device.handle, &setInfo, nullptr, &m_setLayout), "set layout") ||
      !check(m_device.CreateDescriptorPool(m_device.handle, &poolInfo, nullptr, &m_pool), "pool")) {
    return false;
  }
  std::array<VkDescriptorSetLayout, FrameSlots> layouts;
  layouts.fill(m_setLayout);
  const VkDescriptorSetAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = m_pool,
                                               .descriptorSetCount = FrameSlots,
                                               .pSetLayouts = layouts.data()};
  constexpr VkPushConstantRange Range{VK_SHADER_STAGE_COMPUTE_BIT, 0, PushSize};
  const std::array sets{m_masks.set_layout(), m_setLayout};
  const VkPipelineLayoutCreateInfo layoutInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                              .setLayoutCount = static_cast<uint32_t>(sets.size()),
                                              .pSetLayouts = sets.data(),
                                              .pushConstantRangeCount = 1,
                                              .pPushConstantRanges = &Range};
  if (!check(m_device.AllocateDescriptorSets(m_device.handle, &allocation, m_sets.data()), "sets") ||
      !check(m_device.CreatePipelineLayout(m_device.handle, &layoutInfo, nullptr, &m_layout), "layout")) {
    return false;
  }
  const std::array<std::span<const uint32_t>, ShaderCount> shaders{kOracleRays, kAuditPrimary, kAuditMirror};
  for (uint32_t i = 0; i < ShaderCount; ++i) {
    const VkShaderModuleCreateInfo moduleInfo{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                              .codeSize = shaders[i].size_bytes(),
                                              .pCode = shaders[i].data()};
    VkShaderModule module = VK_NULL_HANDLE;
    if (!check(m_device.CreateShaderModule(m_device.handle, &moduleInfo, nullptr, &module), "module")) {
      return false;
    }
    const VkComputePipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                           .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                     .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                     .module = module,
                                                     .pName = "main"},
                                           .layout = m_layout};
    const VkResult result =
        m_device.CreateComputePipelines(m_device.handle, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipelines[i]);
    m_device.DestroyShaderModule(m_device.handle, module, nullptr);
    if (!check(result, "pipeline")) {
      return false;
    }
  }
  return true;
}

bool AuditPass::create_buffers(uint32_t width, uint32_t height) {
  const VkDeviceSize size =
      sizeof(AuditHeader) + static_cast<VkDeviceSize>(width) * height * AuditStride * sizeof(float) * 4;
  if (!m_values || m_values->size() < size || m_width != width || m_height != height) {
    m_device.DeviceWaitIdle(m_device.handle);
    m_values = Buffer::create(m_device, size,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                  VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              MemoryPlace::Gpu);
    m_readback = Buffer::create(m_device, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryPlace::Readback);
  }
  m_width = width;
  m_height = height;
  return m_values && m_readback;
}

bool AuditPass::record(const FrameContext& context, const SceneBuilder& scene, const AuditStep& step) {
  const uint32_t width = context.session.width();
  const uint32_t height = context.session.height();
  if (step.header.step == 0) {
    m_steps = 0;
    m_finished = false;
  }
  if (!m_ready || step.header.step != m_steps || !create_buffers(width, height)) {
    return false;
  }
  const VkDescriptorSet set = m_sets[context.slot];
  const VkDescriptorBufferInfo values{.buffer = m_values->handle(), .offset = 0, .range = VK_WHOLE_SIZE};
  const VkDescriptorImageInfo color{.imageView = context.session.image(step.colorImage).view,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorImageInfo sky{.imageView = context.session.image(step.skyImage).view,
                                  .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
  const std::array writes{VkWriteDescriptorSet{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                               .dstSet = set,
                                               .dstBinding = ValueBinding,
                                               .descriptorCount = 1,
                                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                               .pBufferInfo = &values},
                          VkWriteDescriptorSet{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                               .dstSet = set,
                                               .dstBinding = ColorBinding,
                                               .descriptorCount = 1,
                                               .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                               .pImageInfo = &color},
                          VkWriteDescriptorSet{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                               .dstSet = set,
                                               .dstBinding = SkyBinding,
                                               .descriptorCount = 1,
                                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                               .pImageInfo = &sky}};
  m_device.UpdateDescriptorSets(m_device.handle, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

  constexpr VkAccessFlags2 ShaderAccess = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
  wait_memory(context, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, ShaderAccess, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
              VK_ACCESS_2_TRANSFER_WRITE_BIT);
  m_device.CmdUpdateBuffer(context.commands, m_values->handle(), 0, sizeof(AuditHeader), &step.header);
  wait_memory(context, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, ShaderAccess);
  const std::array sets{m_masks.set(context.slot), set};
  m_device.CmdBindDescriptorSets(context.commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0,
                                 static_cast<uint32_t>(sets.size()), sets.data(), 0, nullptr);
  m_device.CmdBindPipeline(context.commands, VK_PIPELINE_BIND_POINT_COMPUTE,
                           m_pipelines[shader_index(step.header.kind)]);
  m_masks.push(context, scene, m_layout, static_cast<uint32_t>(step.mask), step.view, 0);
  m_device.CmdDispatch(context.commands, (width + GroupSize - 1) / GroupSize, (height + GroupSize - 1) / GroupSize, 1);
  if (++m_steps == step.header.steps) {
    wait_memory(context, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkBufferCopy region{.srcOffset = 0, .dstOffset = 0, .size = m_values->size()};
    m_device.CmdCopyBuffer(context.commands, m_values->handle(), m_readback->handle(), 1, &region);
    wait_memory(context, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                VK_ACCESS_2_HOST_READ_BIT);
    m_finished = true;
  }
  return true;
}

bool AuditPass::read(AuditResult& result) const {
  if (!m_finished || m_device.DeviceWaitIdle(m_device.handle) != VK_SUCCESS) {
    return false;
  }
  result.width = m_width;
  result.height = m_height;
  result.values.resize(static_cast<size_t>(m_width) * m_height * AuditStride);
  std::memcpy(result.values.data(), static_cast<const uint8_t*>(m_readback->data()) + sizeof(AuditHeader),
              result.values.size() * sizeof(result.values[0]));
  return true;
}
} // namespace foxhollow::vk
