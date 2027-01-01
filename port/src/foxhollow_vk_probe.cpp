#include "foxhollow_vk_probe.hpp"

#include "foxhollow_vk.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <utility>

namespace foxhollow::vk {
namespace {
std::mutex sMutex;
std::vector<Probe> sResults;
} // namespace

void ProbeBuffers::collect(uint32_t slot) {
  auto& state = m_slots[slot];
  const uint32_t count = std::exchange(state.count, 0);
  if (count == 0) {
    return;
  }
  const auto* probes = static_cast<const Probe*>(state.buffer->data());
  std::lock_guard lock{sMutex};
  sResults.assign(probes, probes + count);
}

VkDeviceAddress ProbeBuffers::prepare(const FrameContext& context, const std::vector<Probe>& probes) {
  auto& state = m_slots[context.slot];
  if (probes.empty()) {
    return 0;
  }
  if (!state.buffer) {
    state.buffer = Buffer::create(context.device, sizeof(Probe) * ProbeLimit,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                  MemoryPlace::Readback);
    if (!state.buffer) {
      return 0;
    }
  }
  state.count = std::min(static_cast<uint32_t>(probes.size()), ProbeLimit);
  std::memcpy(state.buffer->data(), probes.data(), state.count * sizeof(Probe));
  return state.buffer->address();
}

void ProbeBuffers::finish(const FrameContext& context) {
  const VkMemoryBarrier2 memory{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &memory};
  context.device.CmdPipelineBarrier2(context.commands, &dependency);
}
} // namespace foxhollow::vk

extern "C" int fhVkProbeResult(uint32_t id, float* share) {
  using namespace foxhollow::vk;
  std::lock_guard lock{sMutex};
  const auto it = std::ranges::find(sResults, id, &Probe::id);
  if (it == sResults.end()) {
    return 0;
  }
  *share = it->share;
  return 1;
}
