#pragma once

#include "foxhollow_vk_accel.hpp"
#include "foxhollow_vk_sky.hpp"

#include <optional>

namespace foxhollow::vk {

enum class Mask : uint32_t {
  Shadow,
  Ambient,
  Reflection,
  Water,
  Light,
  Lava,
};
inline constexpr uint32_t MaskCount = 6;
inline constexpr uint32_t SmoothedMasks = 2;

struct MaskView {
  std::array<float, 12> inverseView{};
  std::array<float, 4> projection{};
  std::array<float, 2> depth{};
  std::array<float, 3> sun{};
  float sunSize = 0.f;
  uint32_t rays = 1;
  bool filtered = true;
  float baseShade = 1.f;
  float radius = 0.f;
  float shadowStrength = 0.f;
  std::array<float, 3> fogColor{};
  std::array<float, 2> fogRange{};
  float intensity = 1.f;
  float fresnel = 1.f;
  uint32_t shading = 0;
};

using MaskViews = std::array<std::optional<MaskView>, MaskCount>;
using MaskImages = std::array<uint32_t, MaskCount>;

inline constexpr uint32_t PushSize = 128;

void wait_compute(const Device& device, VkCommandBuffer commands);

struct MaskStats {
  uint64_t frames = 0;
  uint64_t failures = 0;
  uint64_t timed = 0;
  std::array<double, 3> gpuMs{};
};

class MaskPass {
public:
  explicit MaskPass(const Device& device);
  ~MaskPass();
  MaskPass(const MaskPass&) = delete;
  MaskPass& operator=(const MaskPass&) = delete;

  bool record(const FrameContext& context, SceneBuilder& scene, bool built, const MaskViews& masks,
              const MaskImages& images, const std::vector<Probe>& probes);
  void push(const FrameContext& context, const SceneBuilder& scene, VkPipelineLayout layout, uint32_t mask,
            const MaskView& view, VkDeviceAddress probes) const;
  VkDescriptorSetLayout set_layout() const { return m_setLayout; }
  VkDescriptorSet set(uint32_t slot) const { return m_sets[slot]; }
  const MaskStats& stats(Mask mask) const { return m_stats[static_cast<size_t>(mask)]; }

private:
  static constexpr uint32_t PassCount = 3;
  static constexpr uint32_t QueryCount = MaskCount * PassCount + 1;

  struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
  };

  bool create_pipelines();
  bool create_pipeline(std::span<const uint32_t> shader, uint32_t mask, VkPipeline& pipeline);
  bool create_targets(VkCommandBuffer commands, uint32_t width, uint32_t height, uint32_t wanted);
  void destroy_targets();
  void read_timer(uint32_t slot);
  void clear(const FrameContext& context, uint32_t mask, uint32_t image) const;

  const Device& m_device;
  bool m_ready = false;
  VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
  VkDescriptorPool m_pool = VK_NULL_HANDLE;
  VkPipelineLayout m_layout = VK_NULL_HANDLE;
  std::array<std::array<VkPipeline, PassCount>, MaskCount> m_pipelines{};
  VkPipeline m_probePipeline = VK_NULL_HANDLE;
  ProbeBuffers m_probes;
  SkyPass m_sky;
  std::array<VkDescriptorSet, FrameSlots> m_sets{};
  std::array<Target, 6> m_targets{};
  uint32_t m_width = 0;
  uint32_t m_height = 0;
  VkQueryPool m_queries = VK_NULL_HANDLE;
  std::array<std::array<bool, MaskCount>, FrameSlots> m_timed{};
  std::array<MaskStats, MaskCount> m_stats{};
};

} // namespace foxhollow::vk
