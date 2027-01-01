#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "foxhollow_vk_share.hpp"

#include <windows.h>
#include <vulkan/vulkan_win32.h>
#include <d3d12.h>
#include <dawn/native/D3D12Backend.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#undef CreateSemaphore

namespace foxhollow::vk {
namespace {
using Microsoft::WRL::ComPtr;

constexpr std::array ShareExtensions{
    VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
};

constexpr auto ImageHandleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
constexpr auto FenceHandleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;

class ScopedHandle {
public:
  ~ScopedHandle() {
    if (m_handle != nullptr) {
      CloseHandle(m_handle);
    }
  }
  HANDLE get() const { return m_handle; }
  HANDLE* put() { return &m_handle; }

private:
  HANDLE m_handle = nullptr;
};

struct Functions {
  PFN_vkGetMemoryWin32HandlePropertiesKHR getMemoryProperties = nullptr;
  PFN_vkImportSemaphoreWin32HandleKHR importSemaphore = nullptr;
};

DXGI_FORMAT dxgi_format(wgpu::TextureFormat format) {
  switch (format) {
  case wgpu::TextureFormat::R8Unorm:
    return DXGI_FORMAT_R8_UNORM;
  case wgpu::TextureFormat::R32Float:
    return DXGI_FORMAT_R32_FLOAT;
  case wgpu::TextureFormat::BGRA8Unorm:
    return DXGI_FORMAT_B8G8R8A8_UNORM;
  case wgpu::TextureFormat::RGBA8Unorm:
    return DXGI_FORMAT_R8G8B8A8_UNORM;
  case wgpu::TextureFormat::RGB10A2Unorm:
    return DXGI_FORMAT_R10G10B10A2_UNORM;
  case wgpu::TextureFormat::RGBA16Float:
    return DXGI_FORMAT_R16G16B16A16_FLOAT;
  default:
    return DXGI_FORMAT_UNKNOWN;
  }
}

bool check(HRESULT result, const char* call) {
  if (FAILED(result)) {
    std::fprintf(stderr, "[vk] %s 0x%08lx\n", call, static_cast<unsigned long>(result));
    return false;
  }
  return true;
}

bool check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] %s %d\n", call, result);
    return false;
  }
  return true;
}

class D3d12Session final : public ShareSession {
public:
  D3d12Session(const Device& device, const Functions& functions, uint32_t width, uint32_t height)
  : ShareSession(device, width, height), m_functions(functions) {}

  ~D3d12Session() override {
    for (const auto& [handle, fence] : m_dawnFences) {
      m_device.DestroySemaphore(m_device.handle, fence.semaphore, nullptr);
    }
    if (m_vulkanSemaphore != VK_NULL_HANDLE) {
      m_device.DestroySemaphore(m_device.handle, m_vulkanSemaphore, nullptr);
    }
  }

  bool open(ID3D12Device* d3d12, const wgpu::Device& dawn, std::span<const ImageSpec> specs) {
    m_images.reserve(specs.size());
    m_states.resize(specs.size());
    for (size_t i = 0; i < specs.size(); ++i) {
      if (!open_image(d3d12, dawn, specs[i], m_states[i])) {
        return false;
      }
    }
    ScopedHandle handle;
    if (!check(d3d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_fence)), "CreateFence") ||
        !check(d3d12->CreateSharedHandle(m_fence.Get(), nullptr, GENERIC_ALL, nullptr, handle.put()),
               "CreateSharedHandle")) {
      return false;
    }
    m_vulkanSemaphore = import_fence(handle.get());
    if (m_vulkanSemaphore == VK_NULL_HANDLE) {
      return false;
    }
    wgpu::SharedFenceDXGISharedHandleDescriptor fenceHandle;
    fenceHandle.handle = handle.get();
    wgpu::SharedFenceDescriptor descriptor;
    descriptor.nextInChain = &fenceHandle;
    m_vulkanFence = dawn.ImportSharedFence(&descriptor);
    return m_vulkanFence != nullptr;
  }

  bool begin_dawn(size_t index) override {
    auto& state = m_states[index];
    const bool fromVulkan = m_images[index].spec.flow == ImageFlow::FromVulkan;
    wgpu::SharedTextureMemoryBeginAccessDescriptor descriptor;
    descriptor.concurrentRead = false;
    descriptor.initialized = fromVulkan || state.written;
    descriptor.fenceCount = m_vulkanValue != 0 ? 1 : 0;
    descriptor.fences = &m_vulkanFence;
    descriptor.signaledValueCount = descriptor.fenceCount;
    descriptor.signaledValues = &m_vulkanValue;
    if (!state.memory.BeginAccess(m_images[index].texture, &descriptor)) {
      std::fprintf(stderr, "[vk] BeginAccess %zu\n", index);
      return false;
    }
    state.written = true;
    return true;
  }

  bool end_dawn(size_t index) override {
    wgpu::SharedTextureMemoryEndAccessState access;
    if (!m_states[index].memory.EndAccess(m_images[index].texture, &access)) {
      std::fprintf(stderr, "[vk] EndAccess %zu\n", index);
      return false;
    }
    for (size_t i = 0; i < access.fenceCount; ++i) {
      wgpu::SharedFenceDXGISharedHandleExportInfo handle;
      wgpu::SharedFenceExportInfo info;
      info.nextInChain = &handle;
      access.fences[i].ExportInfo(&info);
      auto it = m_dawnFences.find(handle.handle);
      if (it == m_dawnFences.end()) {
        const VkSemaphore semaphore = import_fence(handle.handle);
        if (semaphore == VK_NULL_HANDLE) {
          return false;
        }
        it = m_dawnFences.emplace(handle.handle, DawnFence{access.fences[i], semaphore}).first;
      }
      it->second.value = std::max(it->second.value, access.signaledValues[i]);
      it->second.pending = true;
    }
    return true;
  }

  SubmitSync take_sync() override {
    SubmitSync sync;
    for (auto& [handle, fence] : m_dawnFences) {
      if (fence.pending) {
        sync.waits.push_back(semaphore_info(fence.semaphore, fence.value));
        fence.pending = false;
      }
    }
    sync.signals.push_back(semaphore_info(m_vulkanSemaphore, ++m_vulkanValue));
    return sync;
  }

private:
  struct ImageState {
    wgpu::SharedTextureMemory memory;
    bool written = false;
  };

  struct DawnFence {
    wgpu::SharedFence fence;
    VkSemaphore semaphore = VK_NULL_HANDLE;
    uint64_t value = 0;
    bool pending = false;
  };

  static VkSemaphoreSubmitInfo semaphore_info(VkSemaphore semaphore, uint64_t value) {
    return {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = semaphore,
            .value = value,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
  }

  VkSemaphore import_fence(HANDLE handle) const {
    const VkSemaphoreTypeCreateInfo type{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                         .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    const VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    if (!check(m_device.CreateSemaphore(m_device.handle, &info, nullptr, &semaphore), "vkCreateSemaphore")) {
      return VK_NULL_HANDLE;
    }
    const VkImportSemaphoreWin32HandleInfoKHR import{.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
                                                     .semaphore = semaphore,
                                                     .handleType = FenceHandleType,
                                                     .handle = handle};
    if (!check(m_functions.importSemaphore(m_device.handle, &import), "vkImportSemaphoreWin32HandleKHR")) {
      m_device.DestroySemaphore(m_device.handle, semaphore, nullptr);
      return VK_NULL_HANDLE;
    }
    return semaphore;
  }

  bool open_image(ID3D12Device* d3d12, const wgpu::Device& dawn, const ImageSpec& spec, ImageState& state) {
    const VkFormat format = vulkan_format(spec.format);
    const VkImageUsageFlags usage = shared_usage(spec.format);
    auto& image = m_images.emplace_back();
    image.spec = spec;

    const VkPhysicalDeviceExternalImageFormatInfo externalFormat{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, .handleType = ImageHandleType};
    const VkPhysicalDeviceImageFormatInfo2 formatInfo{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                                      .pNext = &externalFormat,
                                                      .format = format,
                                                      .type = VK_IMAGE_TYPE_2D,
                                                      .tiling = VK_IMAGE_TILING_OPTIMAL,
                                                      .usage = usage};
    VkExternalImageFormatProperties externalProperties{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 properties{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
                                        .pNext = &externalProperties};
    if (!check(m_device.GetPhysicalDeviceImageFormatProperties2(m_device.physical, &formatInfo, &properties),
               "vkGetPhysicalDeviceImageFormatProperties2")) {
      return false;
    }
    if ((externalProperties.externalMemoryProperties.externalMemoryFeatures &
         VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) == 0) {
      std::fprintf(stderr, "[vk] format %d not importable\n", format);
      return false;
    }

    D3D12_RESOURCE_FLAGS flags =
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) {
      flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = m_width,
                                          .Height = m_height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = dxgi_format(spec.format),
                                          .SampleDesc = {.Count = 1},
                                          .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                          .Flags = flags};
    ComPtr<ID3D12Resource> resource;
    ScopedHandle handle;
    if (!check(d3d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &description, D3D12_RESOURCE_STATE_COMMON,
                                              nullptr, IID_PPV_ARGS(&resource)),
               "CreateCommittedResource") ||
        !check(d3d12->CreateSharedHandle(resource.Get(), nullptr, GENERIC_ALL, nullptr, handle.put()),
               "CreateSharedHandle")) {
      return false;
    }

    wgpu::SharedTextureMemoryDXGISharedHandleDescriptor memoryHandle;
    memoryHandle.handle = handle.get();
    memoryHandle.useKeyedMutex = false;
    wgpu::SharedTextureMemoryDescriptor memoryDescriptor;
    memoryDescriptor.nextInChain = &memoryHandle;
    memoryDescriptor.label = "Foxhollow shared image";
    state.memory = dawn.ImportSharedTextureMemory(&memoryDescriptor);
    image.texture = state.memory ? state.memory.CreateTexture() : nullptr;
    if (!image.texture || image.texture.GetFormat() != spec.format || image.texture.GetWidth() != m_width ||
        image.texture.GetHeight() != m_height) {
      std::fprintf(stderr, "[vk] ImportSharedTextureMemory\n");
      return false;
    }

    const VkExternalMemoryImageCreateInfo externalInfo{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                                       .handleTypes = ImageHandleType};
    const VkImageCreateInfo imageInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                      .pNext = &externalInfo,
                                      .imageType = VK_IMAGE_TYPE_2D,
                                      .format = format,
                                      .extent = {m_width, m_height, 1},
                                      .mipLevels = 1,
                                      .arrayLayers = 1,
                                      .samples = VK_SAMPLE_COUNT_1_BIT,
                                      .tiling = VK_IMAGE_TILING_OPTIMAL,
                                      .usage = usage,
                                      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (!check(m_device.CreateImage(m_device.handle, &imageInfo, nullptr, &image.image), "vkCreateImage")) {
      return false;
    }
    VkMemoryRequirements requirements;
    m_device.GetImageMemoryRequirements(m_device.handle, image.image, &requirements);
    VkMemoryWin32HandlePropertiesKHR handleProperties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (!check(m_functions.getMemoryProperties(m_device.handle, ImageHandleType, handle.get(), &handleProperties),
               "vkGetMemoryWin32HandlePropertiesKHR")) {
      return false;
    }
    const uint32_t types = requirements.memoryTypeBits & handleProperties.memoryTypeBits;
    if (types == 0) {
      std::fprintf(stderr, "[vk] no image memory type\n");
      return false;
    }
    const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                                                  .image = image.image};
    const VkImportMemoryWin32HandleInfoKHR import{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
                                                  .pNext = &dedicated,
                                                  .handleType = ImageHandleType,
                                                  .handle = handle.get()};
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                          .pNext = &import,
                                          .allocationSize = requirements.size,
                                          .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types))};
    return check(m_device.AllocateMemory(m_device.handle, &allocation, nullptr, &image.memory), "vkAllocateMemory") &&
           check(m_device.BindImageMemory(m_device.handle, image.image, image.memory, 0), "vkBindImageMemory");
  }

  Functions m_functions;
  std::vector<ImageState> m_states;
  std::unordered_map<void*, DawnFence> m_dawnFences;
  ComPtr<ID3D12Fence> m_fence;
  wgpu::SharedFence m_vulkanFence;
  VkSemaphore m_vulkanSemaphore = VK_NULL_HANDLE;
  uint64_t m_vulkanValue = 0;
};

class D3d12Backend final : public ShareBackend {
public:
  D3d12Backend(const wgpu::Device& dawn, ComPtr<ID3D12Device> d3d12) : m_dawn(dawn), m_d3d12(std::move(d3d12)) {}

  GpuId gpu() const override {
    const LUID luid = m_d3d12->GetAdapterLuid();
    GpuId id{.hasLuid = true};
    static_assert(sizeof(luid) == sizeof(id.luid));
    std::memcpy(id.luid.data(), &luid, sizeof(luid));
    return id;
  }

  std::span<const char* const> extensions() const override { return ShareExtensions; }

  bool attach(const Device& device) override {
    m_device = &device;
    m_functions.getMemoryProperties =
        device.load<PFN_vkGetMemoryWin32HandlePropertiesKHR>("vkGetMemoryWin32HandlePropertiesKHR");
    m_functions.importSemaphore = device.load<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR");
    return m_functions.getMemoryProperties != nullptr && m_functions.importSemaphore != nullptr;
  }

  std::unique_ptr<ShareSession> create_session(uint32_t width, uint32_t height,
                                               std::span<const ImageSpec> specs) override {
    auto session = std::make_unique<D3d12Session>(*m_device, m_functions, width, height);
    if (!session->open(m_d3d12.Get(), m_dawn, specs)) {
      return nullptr;
    }
    return session;
  }

private:
  wgpu::Device m_dawn;
  ComPtr<ID3D12Device> m_d3d12;
  const Device* m_device = nullptr;
  Functions m_functions;
};
} // namespace

std::unique_ptr<ShareBackend> create_d3d12_backend(const wgpu::Device& device) {
  if (!device.HasFeature(wgpu::FeatureName::SharedTextureMemoryDXGISharedHandle) ||
      !device.HasFeature(wgpu::FeatureName::SharedFenceDXGISharedHandle)) {
    std::fprintf(stderr, "[vk] no shared handles\n");
    return nullptr;
  }
  auto d3d12 = dawn::native::d3d12::GetD3D12Device(device.Get());
  if (!d3d12) {
    return nullptr;
  }
  return std::make_unique<D3d12Backend>(device, std::move(d3d12));
}

} // namespace foxhollow::vk
