#include "foxhollow_vk_buffer.hpp"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <utility>

namespace foxhollow::vk {
namespace {
constexpr VkDeviceSize PoolChunkSize = 16 * 1024 * 1024;
constexpr VkDeviceSize PoolAlignment = 256;

bool find_memory(const Device& device, uint32_t bits, MemoryPlace place, uint32_t& type) {
  constexpr VkMemoryPropertyFlags Visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  switch (place) {
  case MemoryPlace::Gpu:
    return device.memory_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type);
  case MemoryPlace::Upload:
    return device.memory_type(bits, Visible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type) ||
           device.memory_type(bits, Visible, type);
  case MemoryPlace::Readback:
    return device.memory_type(bits, Visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, type) ||
           device.memory_type(bits, Visible, type);
  }
  return false;
}
} // namespace

std::optional<Buffer> Buffer::create(const Device& device, VkDeviceSize size, VkBufferUsageFlags usage,
                                     MemoryPlace place) {
  Buffer out;
  out.m_device = &device;
  out.m_size = size;
  const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
  if (const VkResult result = device.CreateBuffer(device.handle, &info, nullptr, &out.m_buffer); result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] vkCreateBuffer %d\n", result);
    return std::nullopt;
  }
  VkMemoryRequirements requirements;
  device.GetBufferMemoryRequirements(device.handle, out.m_buffer, &requirements);
  uint32_t type = 0;
  if (!find_memory(device, requirements.memoryTypeBits, place, type)) {
    std::fprintf(stderr, "[vk] no buffer memory type\n");
    return std::nullopt;
  }
  const bool addressable = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0;
  const VkMemoryAllocateFlagsInfo flags{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
  const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                        .pNext = addressable ? &flags : nullptr,
                                        .allocationSize = requirements.size,
                                        .memoryTypeIndex = type};
  VkResult result = device.AllocateMemory(device.handle, &allocation, nullptr, &out.m_memory);
  if (result == VK_SUCCESS) {
    result = device.BindBufferMemory(device.handle, out.m_buffer, out.m_memory, 0);
  }
  if (result == VK_SUCCESS && place != MemoryPlace::Gpu) {
    result = device.MapMemory(device.handle, out.m_memory, 0, VK_WHOLE_SIZE, 0, &out.m_data);
  }
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] buffer memory %d\n", result);
    return std::nullopt;
  }
  if (addressable) {
    const VkBufferDeviceAddressInfo address{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                                            .buffer = out.m_buffer};
    out.m_address = device.GetBufferDeviceAddress(device.handle, &address);
  }
  return out;
}

Buffer::~Buffer() {
  if (m_buffer != VK_NULL_HANDLE) {
    m_device->DestroyBuffer(m_device->handle, m_buffer, nullptr);
  }
  if (m_memory != VK_NULL_HANDLE) {
    m_device->FreeMemory(m_device->handle, m_memory, nullptr);
  }
}

Buffer::Buffer(Buffer&& other) noexcept { swap(other); }

Buffer& Buffer::operator=(Buffer&& other) noexcept {
  Buffer moved{std::move(other)};
  swap(moved);
  return *this;
}

void Buffer::swap(Buffer& other) noexcept {
  std::swap(m_device, other.m_device);
  std::swap(m_buffer, other.m_buffer);
  std::swap(m_memory, other.m_memory);
  std::swap(m_size, other.m_size);
  std::swap(m_address, other.m_address);
  std::swap(m_data, other.m_data);
}

std::optional<VkDeviceSize> RangeList::take(VkDeviceSize size) {
  for (const auto [offset, length] : m_gaps) {
    if (length < size) {
      continue;
    }
    m_gaps.erase(offset);
    if (length > size) {
      m_gaps.emplace(offset + size, length - size);
    }
    return offset;
  }
  return std::nullopt;
}

VkDeviceSize RangeList::give(VkDeviceSize offset, VkDeviceSize size) {
  auto it = m_gaps.emplace(offset, size).first;
  if (const auto next = std::next(it); next != m_gaps.end() && it->first + it->second == next->first) {
    it->second += next->second;
    m_gaps.erase(next);
  }
  if (it != m_gaps.begin()) {
    const auto previous = std::prev(it);
    if (previous->first + previous->second == it->first) {
      previous->second += it->second;
      m_gaps.erase(it);
      it = previous;
    }
  }
  return it->second;
}

std::optional<BufferRange> BufferPool::allocate(VkDeviceSize size) {
  size = (std::max<VkDeviceSize>(size, 1) + PoolAlignment - 1) / PoolAlignment * PoolAlignment;
  size_t slot = m_chunks.size();
  for (size_t i = 0; i < m_chunks.size(); ++i) {
    auto& chunk = m_chunks[i];
    if (chunk.buffer.handle() == VK_NULL_HANDLE) {
      slot = i;
      continue;
    }
    if (const auto offset = chunk.ranges.take(size)) {
      return BufferRange{static_cast<uint32_t>(i), *offset, size, chunk.buffer.handle(),
                         chunk.buffer.address() + *offset};
    }
  }
  auto buffer = Buffer::create(m_device, std::max(size, PoolChunkSize), AccelerationStorageUsage | BuildInputUsage,
                               MemoryPlace::Gpu);
  if (!buffer) {
    return std::nullopt;
  }
  if (slot == m_chunks.size()) {
    m_chunks.emplace_back();
  }
  auto& chunk = m_chunks[slot];
  chunk.buffer = std::move(*buffer);
  m_reserved += chunk.buffer.size();
  if (chunk.buffer.size() > size) {
    chunk.ranges.give(size, chunk.buffer.size() - size);
  }
  return BufferRange{static_cast<uint32_t>(slot), 0, size, chunk.buffer.handle(), chunk.buffer.address()};
}

void BufferPool::free(const BufferRange& range) {
  auto& chunk = m_chunks[range.chunk];
  if (chunk.ranges.give(range.offset, range.size) == chunk.buffer.size()) {
    m_reserved -= chunk.buffer.size();
    chunk = {};
  }
}

} // namespace foxhollow::vk
