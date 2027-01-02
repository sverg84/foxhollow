#include "foxhollow_vk_timing.hpp"

#include <algorithm>
#include <array>
#include <mutex>

namespace foxhollow::vk {
namespace {
using Clock = std::chrono::steady_clock;

constexpr size_t WindowFrames = 60;
constexpr auto StaleAfter = std::chrono::milliseconds(500);
constexpr std::array<const char*, TimingCount> Names{
    "Scene capture", "Off-screen objects", "Command record", "BLAS build", "TLAS build", "Sky",
    "Sun shadows", "Ambient occlusion", "Reflections", "Water", "Local lights", "Lava light",
};

struct Window {
  std::array<float, WindowFrames> values{};
  size_t count = 0;
  size_t next = 0;
  Clock::time_point updated;
};

std::mutex sMutex;
std::array<Window, TimingCount> sWindows;
} // namespace

void add_timing(Timing timing, double ms) {
  const auto now = Clock::now();
  const std::lock_guard lock(sMutex);
  auto& window = sWindows[static_cast<size_t>(timing)];
  if (now - window.updated > StaleAfter) {
    window = {};
  }
  window.values[window.next] = static_cast<float>(ms);
  window.next = (window.next + 1) % WindowFrames;
  window.count = std::min(window.count + 1, WindowFrames);
  window.updated = now;
}

void clear_timings() {
  const std::lock_guard lock(sMutex);
  sWindows = {};
}

TimingSummary summarize_timing(Timing timing) {
  Window window;
  {
    const std::lock_guard lock(sMutex);
    window = sWindows[static_cast<size_t>(timing)];
  }
  if (window.count == 0 || Clock::now() - window.updated > StaleAfter) {
    return {};
  }
  const auto begin = window.values.begin();
  const auto end = begin + static_cast<ptrdiff_t>(window.count);
  std::sort(begin, end);
  const size_t middle = window.count / 2;
  const float median = window.count % 2 != 0 ? window.values[middle]
                                             : (window.values[middle - 1] + window.values[middle]) * 0.5f;
  return {.samples = window.count, .median = median, .minimum = *begin, .maximum = *(end - 1)};
}

const char* timing_name(Timing timing) { return Names[static_cast<size_t>(timing)]; }

} // namespace foxhollow::vk
