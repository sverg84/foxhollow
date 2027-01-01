#include "foxhollow_vk_sky.hpp"
#include "foxhollow_vk_timing.hpp"

#include "sky_fragment.h"
#include "sky_vertex.h"

#include <cstdio>
#include <utility>

namespace foxhollow::vk {
namespace {
constexpr uint32_t FaceSize = 1024;
constexpr std::array Formats{VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16_SFLOAT};
static_assert(Formats.size() == SkyPass::PictureCount);
constexpr VkShaderStageFlags Stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

struct Constants {
  VkDeviceAddress vertices;
  uint32_t texture;
  uint32_t wrap;
  uint32_t face;
  float opacity;
  std::array<float, 3> color;
  std::array<float, 4> tint;
  float fade;
  float fog;
  uint32_t pad;
};
static_assert(sizeof(Constants) == 64);

bool check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] sky %s %d\n", call, result);
    return false;
  }
  return true;
}
} // namespace

SkyPass::SkyPass(const Device& device) : m_device(device) {}

SkyPass::~SkyPass() {
  m_device.DestroyQueryPool(m_device.handle, m_queries, nullptr);
  m_device.DestroyPipeline(m_device.handle, m_pipeline, nullptr);
  m_device.DestroyPipelineLayout(m_device.handle, m_layout, nullptr);
  m_device.DestroySampler(m_device.handle, m_sampler, nullptr);
  for (const auto& picture : m_pictures) {
    for (const auto face : picture.faces) {
      m_device.DestroyImageView(m_device.handle, face, nullptr);
    }
    m_device.DestroyImageView(m_device.handle, picture.cube, nullptr);
    m_device.DestroyImage(m_device.handle, picture.image, nullptr);
    m_device.FreeMemory(m_device.handle, picture.memory, nullptr);
  }
}

bool SkyPass::create(VkDescriptorSetLayout setLayout) {
  const VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                   .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                   .queryCount = FrameSlots * QueryCount};
  if (m_device.CreateQueryPool(m_device.handle, &info, nullptr, &m_queries) != VK_SUCCESS) {
    m_queries = VK_NULL_HANDLE;
  }
  for (uint32_t i = 0; i < PictureCount; ++i) {
    if (!create_picture(m_pictures[i], Formats[i])) {
      return false;
    }
  }
  return create_sampler() && create_pipeline(setLayout);
}

bool SkyPass::create_picture(Picture& picture, VkFormat format) {
  const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = {FaceSize, FaceSize, 1},
                               .mipLevels = 1,
                               .arrayLayers = FaceCount,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
  if (!check(m_device.CreateImage(m_device.handle, &info, nullptr, &picture.image), "image")) {
    return false;
  }
  VkMemoryRequirements requirements;
  m_device.GetImageMemoryRequirements(m_device.handle, picture.image, &requirements);
  VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = requirements.size};
  if (!m_device.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                            allocation.memoryTypeIndex) ||
      !check(m_device.AllocateMemory(m_device.handle, &allocation, nullptr, &picture.memory), "memory") ||
      !check(m_device.BindImageMemory(m_device.handle, picture.image, picture.memory, 0), "bind")) {
    return false;
  }
  VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                             .image = picture.image,
                             .viewType = VK_IMAGE_VIEW_TYPE_CUBE,
                             .format = format,
                             .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, FaceCount}};
  if (!check(m_device.CreateImageView(m_device.handle, &view, nullptr, &picture.cube), "view")) {
    return false;
  }
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.subresourceRange.layerCount = 1;
  for (auto& face : picture.faces) {
    if (!check(m_device.CreateImageView(m_device.handle, &view, nullptr, &face), "view")) {
      return false;
    }
    ++view.subresourceRange.baseArrayLayer;
  }
  return true;
}

bool SkyPass::create_sampler() {
  const VkSamplerCreateInfo sampler{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                    .magFilter = VK_FILTER_LINEAR,
                                    .minFilter = VK_FILTER_LINEAR,
                                    .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                    .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                    .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
  return check(m_device.CreateSampler(m_device.handle, &sampler, nullptr, &m_sampler), "sampler");
}

bool SkyPass::create_pipeline(VkDescriptorSetLayout setLayout) {
  constexpr VkPushConstantRange Range{Stages, 0, sizeof(Constants)};
  const VkPipelineLayoutCreateInfo layoutInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                              .setLayoutCount = 1,
                                              .pSetLayouts = &setLayout,
                                              .pushConstantRangeCount = 1,
                                              .pPushConstantRanges = &Range};
  if (!check(m_device.CreatePipelineLayout(m_device.handle, &layoutInfo, nullptr, &m_layout), "layout")) {
    return false;
  }
  const std::array<std::span<const uint32_t>, 2> shaders{kSkyVertex, kSkyFragment};
  constexpr std::array ShaderStages{VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
  std::array<VkPipelineShaderStageCreateInfo, shaders.size()> stages{};
  bool ok = true;
  for (size_t i = 0; i < shaders.size(); ++i) {
    const VkShaderModuleCreateInfo info{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = shaders[i].size_bytes(),
                                        .pCode = shaders[i].data()};
    stages[i] = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = ShaderStages[i],
                 .pName = "main"};
    ok &= check(m_device.CreateShaderModule(m_device.handle, &info, nullptr, &stages[i].module), "module");
  }
  const VkPipelineVertexInputStateCreateInfo input{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  const VkPipelineInputAssemblyStateCreateInfo assembly{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
  constexpr VkViewport Viewport{0.f, 0.f, FaceSize, FaceSize, 0.f, 1.f};
  constexpr VkRect2D Scissor{{0, 0}, {FaceSize, FaceSize}};
  const VkPipelineViewportStateCreateInfo viewport{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                   .viewportCount = 1,
                                                   .pViewports = &Viewport,
                                                   .scissorCount = 1,
                                                   .pScissors = &Scissor};
  const VkPipelineRasterizationStateCreateInfo raster{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .lineWidth = 1.f};
  const VkPipelineMultisampleStateCreateInfo samples{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
  constexpr VkPipelineColorBlendAttachmentState Over{
      .blendEnable = VK_TRUE,
      .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
      .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      .colorBlendOp = VK_BLEND_OP_ADD,
      .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
      .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      .alphaBlendOp = VK_BLEND_OP_ADD,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                        VK_COLOR_COMPONENT_A_BIT};
  std::array<VkPipelineColorBlendAttachmentState, PictureCount> blends;
  blends.fill(Over);
  const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                  .attachmentCount = PictureCount,
                                                  .pAttachments = blends.data()};
  const VkPipelineRenderingCreateInfo rendering{.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .colorAttachmentCount = PictureCount,
                                                .pColorAttachmentFormats = Formats.data()};
  const VkGraphicsPipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = static_cast<uint32_t>(stages.size()),
                                          .pStages = stages.data(),
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &samples,
                                          .pColorBlendState = &blend,
                                          .layout = m_layout};
  ok = ok && check(m_device.CreateGraphicsPipelines(m_device.handle, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline),
                   "pipeline");
  for (const auto& stage : stages) {
    m_device.DestroyShaderModule(m_device.handle, stage.module, nullptr);
  }
  return ok;
}

void SkyPass::bind(VkDescriptorSet set, uint32_t binding) const {
  std::array<VkDescriptorImageInfo, PictureCount> images;
  for (uint32_t i = 0; i < PictureCount; ++i) {
    images[i] = {m_sampler, m_pictures[i].cube, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  }
  const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = set,
                                   .dstBinding = binding,
                                   .descriptorCount = PictureCount,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   .pImageInfo = images.data()};
  m_device.UpdateDescriptorSets(m_device.handle, 1, &write, 0, nullptr);
}

void SkyPass::read_timer(uint32_t slot) {
  std::array<uint64_t, QueryCount> times{};
  if (std::exchange(m_timed[slot], false) &&
      m_device.GetQueryPoolResults(m_device.handle, m_queries, slot * QueryCount, QueryCount, sizeof(times),
                                   times.data(), sizeof(times[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
    add_timing(Timing::Sky, static_cast<double>(times[1] - times[0]) * m_device.timestampPeriod / 1e6);
  }
}

void SkyPass::change_layout(VkCommandBuffer commands, bool drawing) const {
  std::array<VkImageMemoryBarrier2, PictureCount> barriers;
  barriers.fill({
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = drawing ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      .srcAccessMask = drawing ? VK_ACCESS_2_NONE : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
      .dstStageMask = drawing ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = drawing ? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
                               : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
      .oldLayout = drawing ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .newLayout = drawing ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, FaceCount}});
  for (uint32_t i = 0; i < PictureCount; ++i) {
    barriers[i].image = m_pictures[i].image;
  }
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = PictureCount,
                                    .pImageMemoryBarriers = barriers.data()};
  m_device.CmdPipelineBarrier2(commands, &dependency);
}

void SkyPass::record(const FrameContext& context, VkDescriptorSet set, const std::vector<SkyDraw>& draws) {
  const VkCommandBuffer commands = context.commands;
  read_timer(context.slot);
  if (draws.empty() && m_prepared) {
    return;
  }
  const uint32_t firstQuery = context.slot * QueryCount;
  if (m_queries != VK_NULL_HANDLE) {
    m_device.CmdResetQueryPool(commands, m_queries, firstQuery, QueryCount);
    m_device.CmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queries, firstQuery);
  }
  change_layout(commands, true);
  m_device.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
  m_device.CmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &set, 0, nullptr);
  for (uint32_t face = 0; face < FaceCount; ++face) {
    std::array<VkRenderingAttachmentInfo, PictureCount> targets;
    for (uint32_t i = 0; i < PictureCount; ++i) {
      targets[i] = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = m_pictures[i].faces[face],
                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    }
    const VkRenderingInfo rendering{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                    .renderArea = {{0, 0}, {FaceSize, FaceSize}},
                                    .layerCount = 1,
                                    .colorAttachmentCount = PictureCount,
                                    .pColorAttachments = targets.data()};
    m_device.CmdBeginRendering(commands, &rendering);
    for (const auto& draw : draws) {
      const Constants constants{.vertices = draw.vertices,
                                .texture = draw.texture,
                                .wrap = draw.wrap,
                                .face = face,
                                .opacity = draw.opacity,
                                .color = draw.color,
                                .tint = draw.tint,
                                .fade = draw.fade,
                                .fog = draw.fog ? 1.f : 0.f};
      m_device.CmdPushConstants(commands, m_layout, Stages, 0, sizeof(constants), &constants);
      m_device.CmdDraw(commands, draw.count, 1, 0, 0);
    }
    m_device.CmdEndRendering(commands);
  }
  change_layout(commands, false);
  if (m_queries != VK_NULL_HANDLE) {
    m_device.CmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queries, firstQuery + 1);
    m_timed[context.slot] = true;
  }
  m_prepared = true;
}

} // namespace foxhollow::vk
