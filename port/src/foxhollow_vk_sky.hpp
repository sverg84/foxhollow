#pragma once

#include "foxhollow_vk_accel.hpp"

namespace foxhollow::vk {

class SkyPass {
public:
  static constexpr uint32_t PictureCount = 2;

  explicit SkyPass(const Device& device);
  ~SkyPass();
  SkyPass(const SkyPass&) = delete;
  SkyPass& operator=(const SkyPass&) = delete;

  bool create(VkDescriptorSetLayout setLayout);
  void bind(VkDescriptorSet set, uint32_t binding) const;
  void record(const FrameContext& context, VkDescriptorSet set, const std::vector<SkyDraw>& draws);

private:
  static constexpr uint32_t FaceCount = 6;
  static constexpr uint32_t QueryCount = 2;

  struct Picture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView cube = VK_NULL_HANDLE;
    std::array<VkImageView, FaceCount> faces{};
  };

  bool create_picture(Picture& picture, VkFormat format);
  bool create_sampler();
  bool create_pipeline(VkDescriptorSetLayout setLayout);
  void read_timer(uint32_t slot);
  void change_layout(VkCommandBuffer commands, bool drawing) const;

  const Device& m_device;
  std::array<Picture, PictureCount> m_pictures;
  VkSampler m_sampler = VK_NULL_HANDLE;
  VkPipelineLayout m_layout = VK_NULL_HANDLE;
  VkPipeline m_pipeline = VK_NULL_HANDLE;
  VkQueryPool m_queries = VK_NULL_HANDLE;
  std::array<bool, FrameSlots> m_timed{};
  bool m_prepared = false;
};

} // namespace foxhollow::vk
