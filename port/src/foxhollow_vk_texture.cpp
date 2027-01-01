#include "foxhollow_vk_texture.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

namespace foxhollow::vk {
namespace {
constexpr uint64_t KeepFrames = 600;
constexpr uint64_t EvictInterval = 60;
constexpr VkDeviceSize ChunkSize = 16 * 1024 * 1024;
constexpr VkDeviceSize ImageAlignment = 64 * 1024;
constexpr VkDeviceSize StagingStep = 1024 * 1024;
constexpr VkFormat TextureFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkImageSubresourceRange ColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

VkImageMemoryBarrier2 image_barrier(VkImage image, VkPipelineStageFlags2 sourceStage, VkAccessFlags2 sourceAccess,
                                    VkPipelineStageFlags2 targetStage, VkAccessFlags2 targetAccess,
                                    VkImageLayout from, VkImageLayout to) {
  return {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = sourceStage,
          .srcAccessMask = sourceAccess,
          .dstStageMask = targetStage,
          .dstAccessMask = targetAccess,
          .oldLayout = from,
          .newLayout = to,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = image,
          .subresourceRange = ColorRange};
}
} // namespace

TextureStore::TextureStore(const Device& device) : m_device(device) {
  constexpr std::array Modes{VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                             VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
  for (uint32_t i = 0; i < m_samplers.size(); ++i) {
    const VkSamplerCreateInfo info{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                   .magFilter = VK_FILTER_LINEAR,
                                   .minFilter = VK_FILTER_LINEAR,
                                   .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   .addressModeU = Modes[i / WrapModes],
                                   .addressModeV = Modes[i % WrapModes],
                                   .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (m_device.CreateSampler(m_device.handle, &info, nullptr, &m_samplers[i]) != VK_SUCCESS) {
      ++m_failures;
    }
  }
}

TextureStore::~TextureStore() {
  for (auto& entry : m_entries) {
    destroy(entry.image);
  }
  for (auto& retired : m_retired) {
    destroy(retired.image);
  }
  for (const auto& chunk : m_chunks) {
    m_device.FreeMemory(m_device.handle, chunk.memory, nullptr);
  }
  for (const auto sampler : m_samplers) {
    m_device.DestroySampler(m_device.handle, sampler, nullptr);
  }
}

bool TextureStore::place(const VkMemoryRequirements& requirements, Image& out) {
  uint32_t type;
  if (requirements.alignment > ImageAlignment ||
      !m_device.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type)) {
    return false;
  }
  out.size = (requirements.size + ImageAlignment - 1) / ImageAlignment * ImageAlignment;
  for (uint32_t i = 0; i < m_chunks.size(); ++i) {
    if (m_chunks[i].type != type) {
      continue;
    }
    if (const auto offset = m_chunks[i].ranges.take(out.size)) {
      out.chunk = i;
      out.offset = *offset;
      return true;
    }
  }
  const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                        .allocationSize = std::max(out.size, ChunkSize),
                                        .memoryTypeIndex = type};
  Chunk chunk{.type = type};
  if (m_device.AllocateMemory(m_device.handle, &allocation, nullptr, &chunk.memory) != VK_SUCCESS) {
    return false;
  }
  m_reserved += allocation.allocationSize;
  chunk.ranges.give(0, allocation.allocationSize);
  out.chunk = static_cast<uint32_t>(m_chunks.size());
  out.offset = *chunk.ranges.take(out.size);
  m_chunks.push_back(std::move(chunk));
  return true;
}

bool TextureStore::create(const TextureKey& key, Image& out) {
  const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = TextureFormat,
                               .extent = {key.width, key.height, 1},
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
  if (m_device.CreateImage(m_device.handle, &info, nullptr, &out.image) != VK_SUCCESS) {
    return false;
  }
  VkMemoryRequirements requirements;
  m_device.GetImageMemoryRequirements(m_device.handle, out.image, &requirements);
  if (!place(requirements, out)) {
    out.size = 0;
    return false;
  }
  const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = out.image,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                   .format = TextureFormat,
                                   .subresourceRange = ColorRange};
  return m_device.BindImageMemory(m_device.handle, out.image, m_chunks[out.chunk].memory, out.offset) == VK_SUCCESS &&
         m_device.CreateImageView(m_device.handle, &view, nullptr, &out.view) == VK_SUCCESS;
}

void TextureStore::destroy(Image& image) {
  if (image.view != VK_NULL_HANDLE) {
    m_device.DestroyImageView(m_device.handle, image.view, nullptr);
  }
  if (image.image != VK_NULL_HANDLE) {
    m_device.DestroyImage(m_device.handle, image.image, nullptr);
  }
  if (image.size != 0) {
    m_chunks[image.chunk].ranges.give(image.offset, image.size);
  }
  image = {};
}

void TextureStore::evict() {
  std::erase_if(m_retired, [this](Retired& retired) {
    if (retired.frame + FrameSlots >= m_frame) {
      return false;
    }
    destroy(retired.image);
    return true;
  });
  if (m_frame % EvictInterval != 0) {
    return;
  }
  std::erase_if(m_indices, [this](const auto& item) {
    auto& entry = m_entries[item.second];
    if (entry.lastUsed + KeepFrames >= m_frame) {
      return false;
    }
    m_retired.push_back({entry.image, m_frame});
    entry = {};
    m_free.push_back(item.second);
    return true;
  });
}

void TextureStore::upload(const FrameContext& context, const std::vector<TextureUpload>& uploads) {
  ++m_frame;
  evict();
  VkDeviceSize size = 0;
  for (const auto& upload : uploads) {
    size += upload.pixels.size();
  }
  if (size == 0) {
    return;
  }
  auto& staging = m_staging[context.slot];
  if (!staging || staging->size() < size) {
    staging.reset();
    staging = Buffer::create(m_device, (size + StagingStep - 1) / StagingStep * StagingStep,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryPlace::Upload);
    if (!staging) {
      m_failures += uploads.size();
      return;
    }
  }

  std::vector<VkImageMemoryBarrier2> before;
  std::vector<VkImageMemoryBarrier2> after;
  std::vector<VkBufferImageCopy> copies;
  VkDeviceSize offset = 0;
  for (const auto& upload : uploads) {
    Image image;
    if (!create(upload.key, image)) {
      std::fprintf(stderr, "[vk] texture %ux%u\n", upload.key.width, upload.key.height);
      destroy(image);
      ++m_failures;
      continue;
    }
    auto it = m_indices.find(upload.key);
    if (it == m_indices.end()) {
      uint32_t index = static_cast<uint32_t>(m_entries.size());
      if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
      } else if (index < TextureLimit) {
        m_entries.emplace_back();
      } else {
        destroy(image);
        ++m_failures;
        continue;
      }
      it = m_indices.emplace(upload.key, index).first;
    }
    auto& entry = m_entries[it->second];
    if (entry.image.image != VK_NULL_HANDLE) {
      m_retired.push_back({entry.image, m_frame});
    }
    entry = {.key = upload.key, .image = image, .lastUsed = m_frame};
    std::memcpy(static_cast<std::byte*>(staging->data()) + offset, upload.pixels.data(), upload.pixels.size());
    copies.push_back({.bufferOffset = offset,
                      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .imageExtent = {upload.key.width, upload.key.height, 1}});
    offset += upload.pixels.size();
    before.push_back(image_barrier(image.image, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));
    after.push_back(image_barrier(image.image, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    ++m_uploads;
  }
  if (copies.empty()) {
    return;
  }
  const auto wait = [&](const std::vector<VkImageMemoryBarrier2>& barriers) {
    const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                      .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
                                      .pImageMemoryBarriers = barriers.data()};
    m_device.CmdPipelineBarrier2(context.commands, &dependency);
  };
  wait(before);
  for (size_t i = 0; i < copies.size(); ++i) {
    m_device.CmdCopyBufferToImage(context.commands, staging->handle(), before[i].image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copies[i]);
  }
  wait(after);
}

uint32_t TextureStore::index(const TextureKey& key) {
  const auto it = m_indices.find(key);
  if (it == m_indices.end()) {
    return NoTexture;
  }
  m_entries[it->second].lastUsed = m_frame;
  return it->second;
}

void TextureStore::bind(uint32_t slot, VkDescriptorSet set, uint32_t samplerBinding, uint32_t textureBinding) {
  auto& bound = m_bound[slot];
  std::vector<VkWriteDescriptorSet> writes;
  std::array<VkDescriptorImageInfo, WrapModes * WrapModes> samplers{};
  std::vector<VkDescriptorImageInfo> images(m_entries.size());
  if (m_sets[slot] != set) {
    m_sets[slot] = set;
    bound.clear();
    for (size_t i = 0; i < samplers.size(); ++i) {
      samplers[i].sampler = m_samplers[i];
    }
    writes.push_back({.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                      .dstSet = set,
                      .dstBinding = samplerBinding,
                      .descriptorCount = static_cast<uint32_t>(samplers.size()),
                      .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                      .pImageInfo = samplers.data()});
  }
  bound.resize(m_entries.size(), VK_NULL_HANDLE);
  for (uint32_t i = 0; i < m_entries.size(); ++i) {
    const VkImageView view = m_entries[i].image.view;
    if (bound[i] == view) {
      continue;
    }
    bound[i] = view;
    if (view == VK_NULL_HANDLE) {
      continue;
    }
    images[i] = {.imageView = view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    writes.push_back({.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                      .dstSet = set,
                      .dstBinding = textureBinding,
                      .dstArrayElement = i,
                      .descriptorCount = 1,
                      .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                      .pImageInfo = &images[i]});
  }
  if (!writes.empty()) {
    m_device.UpdateDescriptorSets(m_device.handle, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
  }
}

} // namespace foxhollow::vk
