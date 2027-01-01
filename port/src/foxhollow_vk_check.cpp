#include "foxhollow_vk.h"
#include "foxhollow_vk_buffer.hpp"
#include "foxhollow_vk_frame.hpp"
#include "foxhollow_vk_scene.hpp"

#include <aurora/gfx.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using namespace foxhollow::vk;
namespace gfx = aurora::gfx;

constexpr uint64_t BuildTimeoutNs = 5'000'000'000;
constexpr size_t RingSize = 8;

struct Readback {
  wgpu::Buffer buffer;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  std::atomic_bool busy = false;
};

struct Counts {
  std::atomic<uint64_t> frames = 0;
  std::atomic<uint64_t> checked = 0;
  std::atomic<uint64_t> badColor = 0;
  std::atomic<uint64_t> badDepth = 0;
  std::atomic<uint64_t> missed = 0;
};

using Sources = std::array<wgpu::Texture, 2>;

std::shared_ptr<Readback> sReadback;
std::array<Sources, RingSize>& sSources = *new std::array<Sources, RingSize>;
Counts sCounts;
uint32_t sNext;
bool sEnabled;
bool sFailed;
bool sCopied;
uint64_t sFirstSession;
gfx::EncoderTaskId sTask = gfx::InvalidEncoderTask;

bool build_triangle(const Device& device) {
  constexpr std::array<float, 9> Triangle{0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
  auto vertices = Buffer::create(device, sizeof(Triangle), BuildInputUsage, MemoryPlace::Upload);
  if (!vertices || vertices->data() == nullptr || vertices->address() == 0) {
    return false;
  }
  std::memcpy(vertices->data(), Triangle.data(), sizeof(Triangle));

  VkAccelerationStructureGeometryKHR geometry{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                              .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
                                              .flags = VK_GEOMETRY_OPAQUE_BIT_KHR};
  geometry.geometry.triangles = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                                 .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
                                 .vertexData = {.deviceAddress = vertices->address()},
                                 .vertexStride = sizeof(float) * 3,
                                 .maxVertex = 2,
                                 .indexType = VK_INDEX_TYPE_NONE_KHR};
  VkAccelerationStructureBuildGeometryInfoKHR build{
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
      .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
      .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
               VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR,
      .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
      .geometryCount = 1,
      .pGeometries = &geometry};
  constexpr uint32_t Primitives = 1;
  VkAccelerationStructureBuildSizesInfoKHR sizes{.sType =
                                                     VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  device.GetAccelerationStructureBuildSizesKHR(device.handle, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                                               &Primitives, &sizes);
  auto storage =
      Buffer::create(device, sizes.accelerationStructureSize, AccelerationStorageUsage, MemoryPlace::Gpu);
  auto scratch =
      Buffer::create(device, sizes.buildScratchSize + device.scratchAlignment, ScratchUsage, MemoryPlace::Gpu);
  if (!storage || !scratch) {
    return false;
  }

  VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkQueryPool queries = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkDeviceSize compacted = 0;
  VkDeviceAddress address = 0;
  const VkAccelerationStructureCreateInfoKHR structureInfo{
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
      .buffer = storage->handle(),
      .size = sizes.accelerationStructureSize,
      .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR};
  const VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                         .queueFamilyIndex = device.queueFamily};
  const VkQueryPoolCreateInfo queryInfo{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                        .queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                                        .queryCount = 1};
  const VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  bool ok = device.CreateAccelerationStructureKHR(device.handle, &structureInfo, nullptr, &structure) == VK_SUCCESS &&
            device.CreateCommandPool(device.handle, &poolInfo, nullptr, &pool) == VK_SUCCESS &&
            device.CreateQueryPool(device.handle, &queryInfo, nullptr, &queries) == VK_SUCCESS &&
            device.CreateFence(device.handle, &fenceInfo, nullptr, &fence) == VK_SUCCESS;
  if (ok) {
    const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                 .commandPool = pool,
                                                 .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                 .commandBufferCount = 1};
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    ok = device.AllocateCommandBuffers(device.handle, &allocation, &commands) == VK_SUCCESS &&
         device.BeginCommandBuffer(commands, &begin) == VK_SUCCESS;
  }
  if (ok) {
    const VkDeviceSize alignment = device.scratchAlignment != 0 ? device.scratchAlignment : 1;
    build.dstAccelerationStructure = structure;
    build.scratchData.deviceAddress = (scratch->address() + alignment - 1) / alignment * alignment;
    const VkAccelerationStructureBuildRangeInfoKHR range{.primitiveCount = Primitives};
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    device.CmdResetQueryPool(commands, queries, 0, 1);
    device.CmdBuildAccelerationStructuresKHR(commands, 1, &build, &ranges);
    const VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                   .srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                   .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                   .dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR};
    const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                      .memoryBarrierCount = 1,
                                      .pMemoryBarriers = &barrier};
    device.CmdPipelineBarrier2(commands, &dependency);
    device.CmdWriteAccelerationStructuresPropertiesKHR(
        commands, 1, &structure, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, queries, 0);
    const VkCommandBufferSubmitInfo commandInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                                                .commandBuffer = commands};
    const VkSubmitInfo2 submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                               .commandBufferInfoCount = 1,
                               .pCommandBufferInfos = &commandInfo};
    ok = device.EndCommandBuffer(commands) == VK_SUCCESS &&
         device.QueueSubmit2(device.queue, 1, &submit, fence) == VK_SUCCESS &&
         device.WaitForFences(device.handle, 1, &fence, VK_TRUE, BuildTimeoutNs) == VK_SUCCESS &&
         device.GetQueryPoolResults(device.handle, queries, 0, 1, sizeof(compacted), &compacted, sizeof(compacted),
                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS;
    const VkAccelerationStructureDeviceAddressInfoKHR addressInfo{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = structure};
    address = device.GetAccelerationStructureDeviceAddressKHR(device.handle, &addressInfo);
  }
  device.DestroyFence(device.handle, fence, nullptr);
  device.DestroyQueryPool(device.handle, queries, nullptr);
  device.DestroyCommandPool(device.handle, pool, nullptr);
  device.DestroyAccelerationStructureKHR(device.handle, structure, nullptr);
  ok = ok && compacted != 0 && address != 0;
  std::printf("[vk] triangle %s: %llu bytes, %llu compacted\n", ok ? "ok" : "FAILED",
              static_cast<unsigned long long>(sizes.accelerationStructureSize),
              static_cast<unsigned long long>(compacted));
  return ok;
}

void record(const FrameContext& context) {
  const auto& [device, commands, session, slot] = context;
  const VkImageCopy region{.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .extent = {session.width(), session.height(), 1}};
  for (size_t i = 0; i < 2; ++i) {
    device.CmdCopyImage(commands, session.image(i).image, VK_IMAGE_LAYOUT_GENERAL, session.image(i + 2).image,
                        VK_IMAGE_LAYOUT_GENERAL, 1, &region);
  }
}

void copy_images(const gfx::EncoderTaskContext& context, const wgpu::CommandEncoder& encoder, const void* payload,
                 size_t, void*) {
  uint32_t index;
  std::memcpy(&index, payload, sizeof(index));
  const auto& sources = sSources[index];
  const ShareSession* session = frame_session();
  if (session == nullptr) {
    ++sCounts.missed;
    return;
  }
  ++sCounts.frames;
  if (sReadback && sReadback->busy) {
    return;
  }
  if (!sReadback || sReadback->width != session->width() || sReadback->height != session->height()) {
    sReadback = std::make_shared<Readback>();
    sReadback->width = session->width();
    sReadback->height = session->height();
    sReadback->stride = (sReadback->width * 4 + 255) & ~255u;
    const wgpu::BufferDescriptor descriptor{
        .label = "Foxhollow Vulkan check",
        .usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst,
        .size = static_cast<uint64_t>(sReadback->stride) * sReadback->height * 4};
    sReadback->buffer = context.device.CreateBuffer(&descriptor);
  }
  sReadback->busy = true;
  const std::array textures{sources[0], sources[1], session->image(2).texture, session->image(3).texture};
  for (size_t i = 0; i < textures.size(); ++i) {
    const wgpu::TexelCopyTextureInfo from{.texture = textures[i]};
    const wgpu::TexelCopyBufferInfo to{.layout = {.offset = static_cast<uint64_t>(sReadback->stride) *
                                                            sReadback->height * i,
                                                  .bytesPerRow = sReadback->stride,
                                                  .rowsPerImage = sReadback->height},
                                       .buffer = sReadback->buffer};
    const wgpu::Extent3D size{sReadback->width, sReadback->height, 1};
    encoder.CopyTextureToBuffer(&from, &to, &size);
  }
  sCopied = true;
}

void compare_images(const gfx::EncoderTaskCompletionContext&, const void*, size_t, void*) {
  if (!sCopied) {
    return;
  }
  sCopied = false;
  const auto readback = sReadback;
  const uint64_t image = static_cast<uint64_t>(readback->stride) * readback->height;
  readback->buffer.MapAsync(
      wgpu::MapMode::Read, 0, image * 4, wgpu::CallbackMode::AllowSpontaneous,
      [readback, image](wgpu::MapAsyncStatus status, wgpu::StringView) {
        if (status == wgpu::MapAsyncStatus::Success) {
          const auto* data = static_cast<const uint8_t*>(readback->buffer.GetConstMappedRange(0, image * 4));
          for (size_t i = 0; i < 2; ++i) {
            for (uint32_t row = 0; row < readback->height; ++row) {
              const uint8_t* source = data + image * i + static_cast<uint64_t>(readback->stride) * row;
              if (std::memcmp(source, source + image * 2, readback->width * 4) != 0) {
                ++(i == 0 ? sCounts.badColor : sCounts.badDepth);
              }
            }
          }
          readback->buffer.Unmap();
          ++sCounts.checked;
        }
        readback->busy = false;
      });
}
} // namespace

extern "C" void fhVkCheckSet(int enabled) {
  if (sEnabled) {
    gfx::synchronize();
    const uint64_t bad = sCounts.badColor + sCounts.badDepth + sCounts.missed;
    const bool passed = fhVkReady() && sCounts.checked != 0 && bad == 0 && validation_errors() == 0;
    sFailed |= !passed;
    std::printf("[vk] check %s: %llu frames, %llu compared, %llu sessions, bad rows %llu color %llu depth, %llu missed\n",
                passed ? "ok" : "FAILED", static_cast<unsigned long long>(sCounts.frames.exchange(0)),
                static_cast<unsigned long long>(sCounts.checked.exchange(0)),
                static_cast<unsigned long long>(session_count() - sFirstSession),
                static_cast<unsigned long long>(sCounts.badColor.exchange(0)),
                static_cast<unsigned long long>(sCounts.badDepth.exchange(0)),
                static_cast<unsigned long long>(sCounts.missed.exchange(0)));
    std::fflush(stdout);
    release_session();
    sReadback.reset();
    for (auto& sources : sSources) {
      sources = {};
    }
  }
  sEnabled = false;
  if (enabled) {
    gfx::synchronize();
    sFirstSession = session_count();
    const Device* gpu = device();
    sEnabled = gpu != nullptr && build_triangle(*gpu);
    if (!sEnabled) {
      sFailed = true;
      std::printf("[vk] check FAILED: not ready\n");
    }
  }
}

extern "C" int fhVkCheckFailed(void) { return sFailed; }

extern "C" int fhVkCheckFrame(void) {
  if (!sEnabled) {
    return 0;
  }
  gfx::ResolvedTargets targets;
  if (!gfx::resolve_pass({.color = true, .depth = true}, targets) || !targets.colorTexture || !targets.depthTexture) {
    ++sCounts.missed;
    return 1;
  }
  if (sTask == gfx::InvalidEncoderTask) {
    sTask = gfx::register_encoder_task_type(
        {.label = "Foxhollow Vulkan check", .callback = copy_images, .afterSubmit = compare_images});
  }
  const uint32_t index = sNext;
  sNext = (index + 1) % RingSize;
  sSources[index] = {targets.colorTexture, targets.depthTexture};
  if (!submit_frame({.width = targets.width,
                     .height = targets.height,
                     .images = {{targets.colorFormat, ImageFlow::ToVulkan},
                                {wgpu::TextureFormat::R32Float, ImageFlow::ToVulkan},
                                {targets.colorFormat, ImageFlow::FromVulkan},
                                {wgpu::TextureFormat::R32Float, ImageFlow::FromVulkan}},
                     .sources = {targets.colorTexture, targets.depthTexture},
                     .record =
                         [scene = take_scene()](const FrameContext& context) {
                           record(context);
                           if (scene) {
                             scene(context);
                           }
                         }})) {
    ++sCounts.missed;
    return 1;
  }
  gfx::push_encoder_task(sTask, &index, sizeof(index));
  return 1;
}
