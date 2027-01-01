#pragma once

#include "foxhollow_vk_device.hpp"

#include <map>
#include <optional>
#include <vector>

namespace foxhollow::vk {

inline constexpr VkBufferUsageFlags AccelerationStorageUsage =
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
inline constexpr VkBufferUsageFlags BuildInputUsage =
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
inline constexpr VkBufferUsageFlags ScratchUsage =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

enum class MemoryPlace {
  Gpu,
  Upload,
  Readback,
};

class Buffer {
public:
  static std::optional<Buffer> create(const Device& device, VkDeviceSize size, VkBufferUsageFlags usage,
                                      MemoryPlace place);
  Buffer() = default;
  ~Buffer();
  Buffer(Buffer&& other) noexcept;
  Buffer& operator=(Buffer&& other) noexcept;
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;

  VkBuffer handle() const { return m_buffer; }
  VkDeviceSize size() const { return m_size; }
  VkDeviceAddress address() const { return m_address; }
  void* data() const { return m_data; }

private:
  void swap(Buffer& other) noexcept;

  const Device* m_device = nullptr;
  VkBuffer m_buffer = VK_NULL_HANDLE;
  VkDeviceMemory m_memory = VK_NULL_HANDLE;
  VkDeviceSize m_size = 0;
  VkDeviceAddress m_address = 0;
  void* m_data = nullptr;
};

class RangeList {
public:
  std::optional<VkDeviceSize> take(VkDeviceSize size);
  VkDeviceSize give(VkDeviceSize offset, VkDeviceSize size);

private:
  std::map<VkDeviceSize, VkDeviceSize> m_gaps;
};

struct BufferRange {
  uint32_t chunk = 0;
  VkDeviceSize offset = 0;
  VkDeviceSize size = 0;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceAddress address = 0;
};

class BufferPool {
public:
  explicit BufferPool(const Device& device) : m_device(device) {}

  std::optional<BufferRange> allocate(VkDeviceSize size);
  void free(const BufferRange& range);
  VkDeviceSize reserved() const { return m_reserved; }

private:
  struct Chunk {
    Buffer buffer;
    RangeList ranges;
  };

  const Device& m_device;
  std::vector<Chunk> m_chunks;
  VkDeviceSize m_reserved = 0;
};

} // namespace foxhollow::vk
