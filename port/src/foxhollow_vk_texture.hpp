#pragma once

#include "foxhollow_vk_buffer.hpp"
#include "foxhollow_vk_frame.hpp"

#include <array>
#include <memory>
#include <unordered_map>
#include <vector>

namespace foxhollow::vk {

inline constexpr uint32_t TextureLimit = 1024;
inline constexpr uint32_t WrapModes = 3;
inline constexpr uint32_t NoTexture = UINT32_MAX;

struct TextureKey {
  const void* data = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;

  bool operator==(const TextureKey&) const = default;
};

struct TextureHash {
  size_t operator()(const TextureKey& key) const {
    return std::hash<const void*>{}(key.data) ^ (size_t{key.width} << 40) ^ (size_t{key.height} << 20) ^ key.format;
  }
};

struct TextureUpload {
  TextureKey key;
  std::vector<uint8_t> pixels;
};

class TextureStore {
public:
  explicit TextureStore(const Device& device);
  ~TextureStore();
  TextureStore(const TextureStore&) = delete;
  TextureStore& operator=(const TextureStore&) = delete;

  void upload(const FrameContext& context, const std::vector<TextureUpload>& uploads);
  uint32_t index(const TextureKey& key);
  void bind(uint32_t slot, VkDescriptorSet set, uint32_t samplerBinding, uint32_t textureBinding);
  size_t count() const { return m_indices.size(); }
  VkDeviceSize reserved() const { return m_reserved; }
  uint64_t uploads() const { return m_uploads; }
  uint64_t failures() const { return m_failures; }

private:
  struct Chunk {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t type = 0;
    RangeList ranges;
  };

  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t chunk = 0;
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
  };

  struct Entry {
    TextureKey key;
    Image image;
    uint64_t lastUsed = 0;
  };

  struct Retired {
    Image image;
    uint64_t frame = 0;
  };

  bool create(const TextureKey& key, Image& out);
  bool place(const VkMemoryRequirements& requirements, Image& out);
  void destroy(Image& image);
  void evict();

  const Device& m_device;
  std::array<VkSampler, WrapModes * WrapModes> m_samplers{};
  std::vector<Chunk> m_chunks;
  std::vector<Entry> m_entries;
  std::vector<uint32_t> m_free;
  std::vector<Retired> m_retired;
  std::unordered_map<TextureKey, uint32_t, TextureHash> m_indices;
  std::array<std::optional<Buffer>, FrameSlots> m_staging;
  std::array<std::vector<VkImageView>, FrameSlots> m_bound;
  std::array<VkDescriptorSet, FrameSlots> m_sets{};
  VkDeviceSize m_reserved = 0;
  uint64_t m_frame = 0;
  uint64_t m_uploads = 0;
  uint64_t m_failures = 0;
};

} // namespace foxhollow::vk
