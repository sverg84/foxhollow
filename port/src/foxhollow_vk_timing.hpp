#pragma once

#include <chrono>
#include <cstddef>

namespace foxhollow::vk {

enum class Timing : size_t {
  Capture,
  OffScreen,
  Record,
  BottomLevel,
  TopLevel,
  Sky,
  Shadow,
  Ambient,
  Reflection,
  Water,
  Light,
  Lava,
  Count,
};
inline constexpr size_t TimingCount = static_cast<size_t>(Timing::Count);
inline constexpr size_t TimingCpuCount = static_cast<size_t>(Timing::BottomLevel);

struct TimingSummary {
  size_t samples = 0;
  float median = 0.f;
  float minimum = 0.f;
  float maximum = 0.f;
};

class Stopwatch {
public:
  double ms() const {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_started).count();
  }

private:
  std::chrono::steady_clock::time_point m_started = std::chrono::steady_clock::now();
};

void add_timing(Timing timing, double ms);
void clear_timings();
TimingSummary summarize_timing(Timing timing);
const char* timing_name(Timing timing);

} // namespace foxhollow::vk
