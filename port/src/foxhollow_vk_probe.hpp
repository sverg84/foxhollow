#pragma once

#include "foxhollow_vk_buffer.hpp"
#include "foxhollow_vk_frame.hpp"

#include <array>
#include <optional>
#include <vector>

namespace foxhollow::vk {

inline constexpr uint32_t ProbeLimit = 64;

struct Probe {
  std::array<float, 3> position{};
  float height = 0.f;
  std::array<uint32_t, 2> skipped{};
  uint32_t id = 0;
  float share = 0.f;
};
static_assert(sizeof(Probe) == 32);

class ProbeBuffers {
public:
  void collect(uint32_t slot);
  VkDeviceAddress prepare(const FrameContext& context, const std::vector<Probe>& probes);
  void finish(const FrameContext& context);

private:
  struct Slot {
    std::optional<Buffer> buffer;
    uint32_t count = 0;
  };
  std::array<Slot, FrameSlots> m_slots;
};

} // namespace foxhollow::vk
