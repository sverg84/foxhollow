#include "foxhollow_vk_share.hpp"

#include <aurora/aurora.h>

#include <algorithm>

namespace foxhollow::vk {

#if defined(_WIN32)
std::unique_ptr<ShareBackend> create_d3d12_backend(const wgpu::Device& device);
#endif

std::unique_ptr<ShareBackend> create_share_backend(const wgpu::Device& device) {
#if defined(_WIN32)
  if (aurora_get_backend() == BACKEND_D3D12) {
    return create_d3d12_backend(device);
  }
#endif
  return nullptr;
}

VkFormat vulkan_format(wgpu::TextureFormat format) {
  switch (format) {
  case wgpu::TextureFormat::R8Unorm:
    return VK_FORMAT_R8_UNORM;
  case wgpu::TextureFormat::R32Float:
    return VK_FORMAT_R32_SFLOAT;
  case wgpu::TextureFormat::BGRA8Unorm:
    return VK_FORMAT_B8G8R8A8_UNORM;
  case wgpu::TextureFormat::RGBA8Unorm:
    return VK_FORMAT_R8G8B8A8_UNORM;
  case wgpu::TextureFormat::RGB10A2Unorm:
    return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  case wgpu::TextureFormat::RGBA16Float:
    return VK_FORMAT_R16G16B16A16_SFLOAT;
  default:
    return VK_FORMAT_UNDEFINED;
  }
}

VkImageUsageFlags shared_usage(wgpu::TextureFormat format) {
  constexpr VkImageUsageFlags Base =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  return format == wgpu::TextureFormat::BGRA8Unorm ? Base : Base | VK_IMAGE_USAGE_STORAGE_BIT;
}

ShareSession::ShareSession(const Device& device, uint32_t width, uint32_t height)
: m_device(device), m_width(width), m_height(height) {}

ShareSession::~ShareSession() {
  for (const auto& image : m_images) {
    if (image.view != VK_NULL_HANDLE) {
      m_device.DestroyImageView(m_device.handle, image.view, nullptr);
    }
    if (image.image != VK_NULL_HANDLE) {
      m_device.DestroyImage(m_device.handle, image.image, nullptr);
    }
    if (image.memory != VK_NULL_HANDLE) {
      m_device.FreeMemory(m_device.handle, image.memory, nullptr);
    }
  }
}

bool ShareSession::create_views() {
  for (auto& image : m_images) {
    const VkImageViewCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                     .image = image.image,
                                     .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                     .format = vulkan_format(image.spec.format),
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (m_device.CreateImageView(m_device.handle, &info, nullptr, &image.view) != VK_SUCCESS) {
      return false;
    }
  }
  return true;
}

void ShareSession::acquire(VkCommandBuffer commands) const {
  if (m_images.empty()) {
    return;
  }
  std::vector<VkImageMemoryBarrier2> barriers;
  for (const auto& image : m_images) {
    barriers.push_back({.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                        .oldLayout = image.acquireLayout,
                        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
                        .dstQueueFamilyIndex = m_device.queueFamily,
                        .image = image.image,
                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}});
  }
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                    .pImageMemoryBarriers = barriers.data()};
  m_device.CmdPipelineBarrier2(commands, &dependency);
}

void ShareSession::release(VkCommandBuffer commands) const {
  if (m_images.empty()) {
    return;
  }
  std::vector<VkImageMemoryBarrier2> barriers;
  for (const auto& image : m_images) {
    barriers.push_back({.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                        .newLayout = image.releaseLayout,
                        .srcQueueFamilyIndex = m_device.queueFamily,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
                        .image = image.image,
                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}});
  }
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                    .pImageMemoryBarriers = barriers.data()};
  m_device.CmdPipelineBarrier2(commands, &dependency);
}

bool ShareSession::matches(uint32_t width, uint32_t height, std::span<const ImageSpec> specs) const {
  return m_width == width && m_height == height &&
         std::ranges::equal(m_images, specs, {}, [](const SharedImage& image) { return image.spec; });
}

} // namespace foxhollow::vk
