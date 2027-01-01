#pragma once

#include "foxhollow_vk_share.hpp"

#include <functional>

namespace foxhollow::vk {

inline constexpr uint32_t FrameSlots = 3;

struct FrameContext {
  const Device& device;
  VkCommandBuffer commands;
  const ShareSession& session;
  uint32_t slot;
};

struct FrameJob {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<ImageSpec> images;
  std::vector<wgpu::Texture> sources;
  std::function<void(const FrameContext&)> record;
};

const Device* device();
bool submit_frame(FrameJob job);
const ShareSession* frame_session();
void release_session();
uint64_t session_count();

} // namespace foxhollow::vk
