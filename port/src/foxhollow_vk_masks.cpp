#include "foxhollow_vk_masks.hpp"
#include "foxhollow_vk_timing.hpp"

#include "ambient_rays.h"
#include "lava_finish.h"
#include "lava_rays.h"
#include "lava_smooth.h"
#include "light_finish.h"
#include "light_probe.h"
#include "light_rays.h"
#include "light_smooth.h"
#include "reflection.h"
#include "shadow_finish.h"
#include "shadow_rays.h"
#include "shadow_smooth.h"
#include "water.h"
#include "water_surface.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>

namespace foxhollow::vk {
namespace {
constexpr uint32_t SceneBinding = 0;
constexpr uint32_t DepthBinding = 1;
constexpr uint32_t ResultBinding = 4;
constexpr uint32_t SamplerBinding = 5;
constexpr uint32_t TextureBinding = 6;
constexpr uint32_t ReflectionBinding = 7;
constexpr uint32_t WaterSurfaceBinding = 8;
constexpr uint32_t WaterBinding = 9;
constexpr uint32_t LightTracedBinding = 10;
constexpr uint32_t LightSmoothedBinding = 11;
constexpr uint32_t LightBinding = 12;
constexpr uint32_t SkyBinding = 13;
constexpr uint32_t LavaTracedBinding = 14;
constexpr uint32_t BindingCount = 15;
constexpr uint32_t GroupSize = 8;
constexpr uint32_t DepthImage = 0;
constexpr uint32_t ResultImage = 1;
constexpr uint32_t ReflectionMask = static_cast<uint32_t>(Mask::Reflection);
constexpr uint32_t WaterMask = static_cast<uint32_t>(Mask::Water);
constexpr uint32_t LightMask = static_cast<uint32_t>(Mask::Light);
constexpr uint32_t LavaMask = static_cast<uint32_t>(Mask::Lava);
constexpr uint32_t WaterTarget = 2;
constexpr uint32_t LightTracedTarget = 3;
constexpr uint32_t LightSmoothedTarget = 4;
constexpr uint32_t LavaTracedTarget = 5;
constexpr uint32_t SharedTargets = 3;
constexpr std::array TargetFormats{VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32G32_UINT,
                                   VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT,
                                   VK_FORMAT_R16G16_SFLOAT};
constexpr VkImageSubresourceRange ColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

struct Constants {
  std::array<float, 12> inverseView;
  std::array<float, 4> projection;
  std::array<float, 2> depth;
  VkDeviceAddress geometries;
  std::array<float, 3> sun;
  float sunSize;
  uint32_t rays;
  uint32_t filtered;
  float baseShade;
  float radius;
  VkDeviceAddress lights;
  VkDeviceAddress probes;
};
static_assert(sizeof(Constants) == PushSize);

struct ReflectionConstants {
  std::array<float, 12> inverseView;
  std::array<float, 4> projection;
  std::array<float, 2> depth;
  VkDeviceAddress geometries;
  std::array<float, 3> sun;
  float shadowStrength;
  uint32_t fogColor;
  std::array<float, 2> fogRange;
  float intensity;
  float fresnel;
  uint32_t shading;
  VkDeviceAddress environment;
};
static_assert(sizeof(ReflectionConstants) == PushSize);

uint32_t pack_color(const std::array<float, 3>& color) {
  uint32_t out = 0;
  for (size_t i = 0; i < color.size(); ++i) {
    out |= static_cast<uint32_t>(std::clamp(color[i], 0.f, 1.f) * 255.f + 0.5f) << (i * 8);
  }
  return out;
}

bool check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] %s %d\n", call, result);
    return false;
  }
  return true;
}
} // namespace

void wait_compute(const Device& device, VkCommandBuffer commands) {
  const VkMemoryBarrier2 memory{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                .dstAccessMask =
                                    VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &memory};
  device.CmdPipelineBarrier2(commands, &dependency);
}

MaskPass::MaskPass(const Device& device) : m_device(device), m_sky(device) {
  const VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                   .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                   .queryCount = FrameSlots * QueryCount};
  if (m_device.CreateQueryPool(m_device.handle, &info, nullptr, &m_queries) != VK_SUCCESS) {
    m_queries = VK_NULL_HANDLE;
  }
  m_ready = create_pipelines();
}

MaskPass::~MaskPass() {
  destroy_targets();
  for (const auto& pipelines : m_pipelines) {
    for (const auto pipeline : pipelines) {
      m_device.DestroyPipeline(m_device.handle, pipeline, nullptr);
    }
  }
  m_device.DestroyPipeline(m_device.handle, m_probePipeline, nullptr);
  m_device.DestroyPipelineLayout(m_device.handle, m_layout, nullptr);
  m_device.DestroyDescriptorPool(m_device.handle, m_pool, nullptr);
  m_device.DestroyDescriptorSetLayout(m_device.handle, m_setLayout, nullptr);
  m_device.DestroyQueryPool(m_device.handle, m_queries, nullptr);
}

bool MaskPass::create_pipelines() {
  std::array<VkDescriptorSetLayoutBinding, BindingCount> bindings{};
  for (uint32_t i = 0; i < bindings.size(); ++i) {
    bindings[i] = {.binding = i,
                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                   .descriptorCount = 1,
                   .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
  }
  bindings[ResultBinding].descriptorCount = SmoothedMasks;
  bindings[SceneBinding].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
  bindings[SamplerBinding].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
  bindings[SamplerBinding].descriptorCount = WrapModes * WrapModes;
  bindings[SamplerBinding].stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
  bindings[TextureBinding].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  bindings[TextureBinding].descriptorCount = TextureLimit;
  bindings[TextureBinding].stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
  bindings[SkyBinding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bindings[SkyBinding].descriptorCount = SkyPass::PictureCount;
  std::array<VkDescriptorBindingFlags, bindings.size()> flags{};
  flags[TextureBinding] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
  std::fill(flags.begin() + ReflectionBinding, flags.end(), VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
  const VkDescriptorSetLayoutBindingFlagsCreateInfo flagInfo{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
      .bindingCount = static_cast<uint32_t>(flags.size()),
      .pBindingFlags = flags.data()};
  const VkDescriptorSetLayoutCreateInfo setInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                .pNext = &flagInfo,
                                                .bindingCount = static_cast<uint32_t>(bindings.size()),
                                                .pBindings = bindings.data()};
  constexpr std::array Sizes{
      VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, FrameSlots},
      VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, FrameSlots * (10 + SmoothedMasks)},
      VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLER, FrameSlots * WrapModes * WrapModes},
      VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, FrameSlots * TextureLimit},
      VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FrameSlots * SkyPass::PictureCount},
  };
  const VkDescriptorPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                            .maxSets = FrameSlots,
                                            .poolSizeCount = static_cast<uint32_t>(Sizes.size()),
                                            .pPoolSizes = Sizes.data()};
  if (!check(m_device.CreateDescriptorSetLayout(m_device.handle, &setInfo, nullptr, &m_setLayout),
             "vkCreateDescriptorSetLayout") ||
      !check(m_device.CreateDescriptorPool(m_device.handle, &poolInfo, nullptr, &m_pool), "vkCreateDescriptorPool")) {
    return false;
  }
  std::array<VkDescriptorSetLayout, FrameSlots> layouts;
  layouts.fill(m_setLayout);
  const VkDescriptorSetAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = m_pool,
                                               .descriptorSetCount = FrameSlots,
                                               .pSetLayouts = layouts.data()};
  constexpr VkPushConstantRange Range{VK_SHADER_STAGE_COMPUTE_BIT, 0, PushSize};
  const VkPipelineLayoutCreateInfo layoutInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                              .setLayoutCount = 1,
                                              .pSetLayouts = &m_setLayout,
                                              .pushConstantRangeCount = 1,
                                              .pPushConstantRanges = &Range};
  if (!check(m_device.AllocateDescriptorSets(m_device.handle, &allocation, m_sets.data()),
             "vkAllocateDescriptorSets") ||
      !check(m_device.CreatePipelineLayout(m_device.handle, &layoutInfo, nullptr, &m_layout),
             "vkCreatePipelineLayout")) {
    return false;
  }

  const std::array<std::array<std::span<const uint32_t>, PassCount>, MaskCount> shaders{
      {{kShadowRays, kShadowSmooth, kShadowFinish},
       {kAmbientRays, kShadowSmooth, kShadowFinish},
       {kReflection},
       {kWaterSurface, kWater},
       {kLightRays, kLightSmooth, kLightFinish},
       {kLavaRays, kLavaSmooth, kLavaFinish}}};
  for (uint32_t mask = 0; mask < MaskCount; ++mask) {
    for (size_t i = 0; i < PassCount && !shaders[mask][i].empty(); ++i) {
      if (!create_pipeline(shaders[mask][i], mask, m_pipelines[mask][i])) {
        return false;
      }
    }
  }
  if (!create_pipeline(kLightProbe, LightMask, m_probePipeline) || !m_sky.create(m_setLayout)) {
    return false;
  }
  for (const auto set : m_sets) {
    m_sky.bind(set, SkyBinding);
  }
  return true;
}

bool MaskPass::create_pipeline(std::span<const uint32_t> shader, uint32_t mask, VkPipeline& pipeline) {
  constexpr VkSpecializationMapEntry ResultEntry{0, 0, sizeof(uint32_t)};
  const VkSpecializationInfo specialization{1, &ResultEntry, sizeof(mask), &mask};
  const VkShaderModuleCreateInfo moduleInfo{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = shader.size_bytes(),
                                            .pCode = shader.data()};
  VkShaderModule module = VK_NULL_HANDLE;
  if (!check(m_device.CreateShaderModule(m_device.handle, &moduleInfo, nullptr, &module), "vkCreateShaderModule")) {
    return false;
  }
  const VkComputePipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                         .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = module,
                                                   .pName = "main",
                                                   .pSpecializationInfo = &specialization},
                                         .layout = m_layout};
  const VkResult result =
      m_device.CreateComputePipelines(m_device.handle, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
  m_device.DestroyShaderModule(m_device.handle, module, nullptr);
  return check(result, "vkCreateComputePipelines");
}

void MaskPass::destroy_targets() {
  for (auto& target : m_targets) {
    m_device.DestroyImageView(m_device.handle, target.view, nullptr);
    m_device.DestroyImage(m_device.handle, target.image, nullptr);
    m_device.FreeMemory(m_device.handle, target.memory, nullptr);
    target = {};
  }
  m_width = 0;
  m_height = 0;
}

bool MaskPass::create_targets(VkCommandBuffer commands, uint32_t width, uint32_t height, uint32_t wanted) {
  if (m_width != width || m_height != height) {
    destroy_targets();
    m_width = width;
    m_height = height;
  }
  std::array<VkImageMemoryBarrier2, TargetFormats.size()> barriers{};
  uint32_t count = 0;
  for (size_t i = 0; i < m_targets.size(); ++i) {
    auto& target = m_targets[i];
    if ((wanted >> i & 1) == 0 || target.view != VK_NULL_HANDLE) {
      continue;
    }
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                 .imageType = VK_IMAGE_TYPE_2D,
                                 .format = TargetFormats[i],
                                 .extent = {width, height, 1},
                                 .mipLevels = 1,
                                 .arrayLayers = 1,
                                 .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .tiling = VK_IMAGE_TILING_OPTIMAL,
                                 .usage = VK_IMAGE_USAGE_STORAGE_BIT};
    if (!check(m_device.CreateImage(m_device.handle, &info, nullptr, &target.image), "vkCreateImage")) {
      return false;
    }
    VkMemoryRequirements requirements;
    m_device.GetImageMemoryRequirements(m_device.handle, target.image, &requirements);
    VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                    .allocationSize = requirements.size};
    if (!m_device.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                              allocation.memoryTypeIndex) ||
        !check(m_device.AllocateMemory(m_device.handle, &allocation, nullptr, &target.memory), "vkAllocateMemory") ||
        !check(m_device.BindImageMemory(m_device.handle, target.image, target.memory, 0), "vkBindImageMemory")) {
      return false;
    }
    const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                     .image = target.image,
                                     .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                     .format = TargetFormats[i],
                                     .subresourceRange = ColorRange};
    if (!check(m_device.CreateImageView(m_device.handle, &view, nullptr, &target.view), "vkCreateImageView")) {
      return false;
    }
    barriers[count++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                   .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                   .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                   .image = target.image,
                   .subresourceRange = ColorRange};
  }
  if (count == 0) {
    return true;
  }
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = count,
                                    .pImageMemoryBarriers = barriers.data()};
  m_device.CmdPipelineBarrier2(commands, &dependency);
  return true;
}

void MaskPass::read_timer(uint32_t slot) {
  const auto timed = std::exchange(m_timed[slot], {});
  if (std::ranges::none_of(timed, std::identity{})) {
    return;
  }
  std::array<uint64_t, QueryCount> times{};
  if (m_device.GetQueryPoolResults(m_device.handle, m_queries, slot * QueryCount, QueryCount, sizeof(times),
                                   times.data(), sizeof(times[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
    return;
  }
  for (size_t mask = 0; mask < MaskCount; ++mask) {
    if (!timed[mask]) {
      continue;
    }
    double total = 0.0;
    for (size_t i = 0; i < PassCount; ++i) {
      const size_t query = mask * PassCount + i;
      const double elapsed = static_cast<double>(times[query + 1] - times[query]) * m_device.timestampPeriod / 1e6;
      m_stats[mask].gpuMs[i] += elapsed;
      total += elapsed;
    }
    constexpr std::array<Timing, MaskCount> Timings{Timing::Shadow, Timing::Ambient, Timing::Reflection,
                                                    Timing::Water, Timing::Light, Timing::Lava};
    add_timing(Timings[mask], total);
    ++m_stats[mask].timed;
  }
}

void MaskPass::clear(const FrameContext& context, uint32_t mask, uint32_t image) const {
  constexpr VkClearColorValue Lit{.float32 = {1.f, 1.f, 1.f, 1.f}};
  constexpr VkClearColorValue Empty{};
  constexpr VkClearColorValue Unlit{.float32 = {0.f, 0.f, 0.f, 1.f}};
  if (image == 0 || image >= context.session.image_count()) {
    return;
  }
  m_device.CmdClearColorImage(context.commands, context.session.image(image).image, VK_IMAGE_LAYOUT_GENERAL,
                              mask == LightMask ? &Unlit : mask >= ReflectionMask ? &Empty : &Lit, 1, &ColorRange);
}

void MaskPass::push(const FrameContext& context, const SceneBuilder& scene, VkPipelineLayout layout, uint32_t mask,
                    const MaskView& view, VkDeviceAddress probes) const {
  if (mask == ReflectionMask || mask == WaterMask) {
    const ReflectionConstants constants{.inverseView = view.inverseView,
                                        .projection = view.projection,
                                        .depth = view.depth,
                                        .geometries = scene.geometry_table(context.slot),
                                        .sun = view.sun,
                                        .shadowStrength = view.shadowStrength,
                                        .fogColor = pack_color(view.fogColor),
                                        .fogRange = view.fogRange,
                                        .intensity = view.intensity,
                                        .fresnel = view.fresnel,
                                        .shading = view.shading,
                                        .environment = scene.environment(context.slot)};
    m_device.CmdPushConstants(context.commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
  } else {
    const Constants constants{.inverseView = view.inverseView,
                              .projection = view.projection,
                              .depth = view.depth,
                              .geometries = scene.geometry_table(context.slot),
                              .sun = view.sun,
                              .sunSize = view.sunSize,
                              .rays = view.rays,
                              .filtered = view.filtered ? 1u : 0u,
                              .baseShade = view.baseShade,
                              .radius = view.radius,
                              .lights = scene.lights(context.slot),
                              .probes = probes};
    m_device.CmdPushConstants(context.commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
  }
}

bool MaskPass::record(const FrameContext& context, SceneBuilder& scene, bool built, const MaskViews& masks,
                      const MaskImages& outputs, const std::vector<Probe>& probes) {
  const uint32_t slot = context.slot;
  const VkCommandBuffer commands = context.commands;
  const uint32_t width = context.session.width();
  const uint32_t height = context.session.height();
  read_timer(slot);
  m_probes.collect(slot);
  const uint32_t wanted = SharedTargets | (masks[WaterMask] ? 1u << WaterTarget : 0u) |
                          (masks[LightMask] ? 1u << LightTracedTarget | 1u << LightSmoothedTarget : 0u) |
                          (masks[LavaMask] ? 1u << LavaTracedTarget : 0u);
  const bool usable = m_ready && built && create_targets(commands, width, height, wanted);
  for (uint32_t mask = 0; mask < MaskCount; ++mask) {
    if (!usable || !masks[mask]) {
      clear(context, mask, outputs[mask]);
    }
    if (!usable && masks[mask]) {
      ++m_stats[mask].failures;
    }
  }
  if (!usable) {
    return false;
  }

  const VkDescriptorSet set = m_sets[slot];
  const VkAccelerationStructureKHR topLevel = scene.top_level(slot);
  const VkWriteDescriptorSetAccelerationStructureKHR sceneInfo{
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
      .accelerationStructureCount = 1,
      .pAccelerationStructures = &topLevel};
  const std::array<VkImageView, 3> views{context.session.image(DepthImage).view, m_targets[0].view, m_targets[1].view};
  static_assert(DepthBinding + views.size() == ResultBinding);
  std::array<VkDescriptorImageInfo, views.size() + SmoothedMasks> images{};
  std::array<VkWriteDescriptorSet, views.size() + 9> writes{};
  writes[0] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
               .pNext = &sceneInfo,
               .dstSet = set,
               .dstBinding = SceneBinding,
               .descriptorCount = 1,
               .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR};
  for (uint32_t i = 0; i < images.size(); ++i) {
    images[i] = {.imageView = i < views.size()
                                  ? views[i]
                                  : context.session.image(ResultImage + i - static_cast<uint32_t>(views.size())).view,
                 .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
  }
  for (uint32_t i = 0; i <= views.size(); ++i) {
    writes[i + 1] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                     .dstSet = set,
                     .dstBinding = DepthBinding + i,
                     .descriptorCount = i < views.size() ? 1 : SmoothedMasks,
                     .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                     .pImageInfo = &images[i]};
  }
  std::array<VkDescriptorImageInfo, 7> extras{};
  uint32_t extraCount = 0;
  const auto add_extra = [&](uint32_t binding, VkImageView view) {
    extras[extraCount] = {.imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    writes[views.size() + 2 + extraCount] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set,
                                             .dstBinding = binding,
                                             .descriptorCount = 1,
                                             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                             .pImageInfo = &extras[extraCount]};
    ++extraCount;
  };
  if (masks[ReflectionMask]) {
    add_extra(ReflectionBinding, context.session.image(outputs[ReflectionMask]).view);
  }
  if (masks[WaterMask]) {
    add_extra(WaterSurfaceBinding, m_targets[WaterTarget].view);
    add_extra(WaterBinding, context.session.image(outputs[WaterMask]).view);
  }
  if (masks[LightMask]) {
    add_extra(LightTracedBinding, m_targets[LightTracedTarget].view);
    add_extra(LightSmoothedBinding, m_targets[LightSmoothedTarget].view);
    add_extra(LightBinding, context.session.image(outputs[LightMask]).view);
  }
  if (masks[LavaMask]) {
    add_extra(LavaTracedBinding, m_targets[LavaTracedTarget].view);
  }
  m_device.UpdateDescriptorSets(m_device.handle, static_cast<uint32_t>(views.size()) + 2 + extraCount, writes.data(),
                                0, nullptr);
  scene.textures().bind(slot, set, SamplerBinding, TextureBinding);
  m_sky.record(context, set, scene.sky(slot));

  const uint32_t firstQuery = slot * QueryCount;
  const auto stamp = [&](uint32_t index) {
    if (m_queries != VK_NULL_HANDLE) {
      m_device.CmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queries, firstQuery + index);
    }
  };
  if (m_queries != VK_NULL_HANDLE) {
    m_device.CmdResetQueryPool(commands, m_queries, firstQuery, QueryCount);
  }
  const VkDeviceAddress probeData = masks[LightMask] ? m_probes.prepare(context, probes) : 0;
  stamp(0);
  m_device.CmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &set, 0, nullptr);
  for (uint32_t mask = 0; mask < MaskCount; ++mask) {
    const auto& view = masks[mask];
    if (view) {
      push(context, scene, m_layout, mask, *view, probeData);
    }
    for (uint32_t i = 0; i < PassCount; ++i) {
      if (view && m_pipelines[mask][i] != VK_NULL_HANDLE) {
        wait_compute(m_device, commands);
        m_device.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelines[mask][i]);
        m_device.CmdDispatch(commands, (width + GroupSize - 1) / GroupSize, (height + GroupSize - 1) / GroupSize, 1);
      }
      if (mask == LightMask && i == 0 && probeData != 0) {
        m_device.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_probePipeline);
        m_device.CmdDispatch(commands, std::min(static_cast<uint32_t>(probes.size()), ProbeLimit), 1, 1);
        m_probes.finish(context);
      }
      stamp(mask * PassCount + i + 1);
    }
    if (view) {
      m_timed[slot][mask] = m_queries != VK_NULL_HANDLE;
      ++m_stats[mask].frames;
    }
  }
  return true;
}

} // namespace foxhollow::vk
