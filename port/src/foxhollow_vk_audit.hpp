#pragma once

#include "foxhollow_vk_masks.hpp"

#include <span>

namespace foxhollow::vk {

enum class AuditKind : uint32_t {
  Shadow,
  Ambient,
  Lights,
  Open,
  Closed,
  Primary,
  Mirror,
  Water,
};
inline constexpr uint32_t AuditStride = 6;

struct AuditHeader {
  uint32_t step = 0;
  uint32_t steps = 1;
  uint32_t kind = 0;
  uint32_t stride = AuditStride;
  uint32_t compare = 0;
  uint32_t view = 0;
  uint32_t hasSky = 0;
  std::array<uint32_t, 9> pad{};
};
static_assert(sizeof(AuditHeader) == 64);

struct SceneHash {
  uint64_t shapes = 0;
  uint64_t places = 0;
  uint64_t surfaces = 0;
  uint64_t lights = 0;
  uint64_t sky = 0;
  uint64_t camera = 0;

  bool operator==(const SceneHash&) const = default;
};

struct AuditStep {
  AuditHeader header;
  Mask mask = Mask::Shadow;
  MaskView view;
  uint32_t colorImage = 0;
  uint32_t skyImage = 0;
};

struct AuditResult {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<std::array<float, 4>> values;
};

class AuditPass {
public:
  AuditPass(const Device& device, const MaskPass& masks);
  ~AuditPass();
  AuditPass(const AuditPass&) = delete;
  AuditPass& operator=(const AuditPass&) = delete;

  bool record(const FrameContext& context, const SceneBuilder& scene, const AuditStep& step);
  bool read(AuditResult& result) const;

private:
  static constexpr uint32_t ShaderCount = 3;

  bool create_pipelines();
  bool create_buffers(uint32_t width, uint32_t height);

  const Device& m_device;
  const MaskPass& m_masks;
  bool m_ready = false;
  uint32_t m_width = 0;
  uint32_t m_height = 0;
  uint32_t m_steps = 0;
  bool m_finished = false;
  std::optional<Buffer> m_values;
  std::optional<Buffer> m_readback;
  VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
  VkDescriptorPool m_pool = VK_NULL_HANDLE;
  VkPipelineLayout m_layout = VK_NULL_HANDLE;
  std::array<VkPipeline, ShaderCount> m_pipelines{};
  std::array<VkDescriptorSet, FrameSlots> m_sets{};
};

} // namespace foxhollow::vk
