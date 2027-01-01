#pragma once

#include "foxhollow_vk_device.hpp"

#include <webgpu/webgpu_cpp.h>

#include <memory>
#include <span>
#include <vector>

namespace foxhollow::vk {

enum class ImageFlow : uint8_t {
  ToVulkan,
  FromVulkan,
};

struct ImageSpec {
  wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
  ImageFlow flow = ImageFlow::ToVulkan;

  bool operator==(const ImageSpec&) const = default;
};

struct SharedImage {
  ImageSpec spec;
  wgpu::Texture texture;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkImageLayout acquireLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkImageLayout releaseLayout = VK_IMAGE_LAYOUT_GENERAL;
};

struct SubmitSync {
  std::vector<VkSemaphoreSubmitInfo> waits;
  std::vector<VkSemaphoreSubmitInfo> signals;
};

class ShareSession {
public:
  virtual ~ShareSession();
  ShareSession(const ShareSession&) = delete;
  ShareSession& operator=(const ShareSession&) = delete;

  virtual bool begin_dawn(size_t index) = 0;
  virtual bool end_dawn(size_t index) = 0;
  virtual SubmitSync take_sync() = 0;

  bool create_views();
  void acquire(VkCommandBuffer commands) const;
  void release(VkCommandBuffer commands) const;
  bool matches(uint32_t width, uint32_t height, std::span<const ImageSpec> specs) const;
  const SharedImage& image(size_t index) const { return m_images[index]; }
  size_t image_count() const { return m_images.size(); }
  uint32_t width() const { return m_width; }
  uint32_t height() const { return m_height; }

protected:
  ShareSession(const Device& device, uint32_t width, uint32_t height);

  const Device& m_device;
  uint32_t m_width;
  uint32_t m_height;
  std::vector<SharedImage> m_images;
};

class ShareBackend {
public:
  virtual ~ShareBackend() = default;
  virtual GpuId gpu() const = 0;
  virtual std::span<const char* const> extensions() const = 0;
  virtual bool attach(const Device& device) = 0;
  virtual std::unique_ptr<ShareSession> create_session(uint32_t width, uint32_t height,
                                                       std::span<const ImageSpec> specs) = 0;
};

std::unique_ptr<ShareBackend> create_share_backend(const wgpu::Device& device);
VkFormat vulkan_format(wgpu::TextureFormat format);
VkImageUsageFlags shared_usage(wgpu::TextureFormat format);

} // namespace foxhollow::vk
