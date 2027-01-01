#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

struct SDL_SharedObject;

namespace foxhollow::vk {

#define FOXHOLLOW_VK_INSTANCE_FUNCTIONS(X)                                                                             \
  X(CreateDevice)                                                                                                      \
  X(DestroyInstance)                                                                                                   \
  X(EnumerateDeviceExtensionProperties)                                                                                \
  X(EnumeratePhysicalDevices)                                                                                          \
  X(GetDeviceProcAddr)                                                                                                 \
  X(GetPhysicalDeviceFeatures2)                                                                                        \
  X(GetPhysicalDeviceImageFormatProperties2)                                                                           \
  X(GetPhysicalDeviceMemoryProperties)                                                                                 \
  X(GetPhysicalDeviceProperties2)                                                                                      \
  X(GetPhysicalDeviceQueueFamilyProperties)

#define FOXHOLLOW_VK_DEVICE_FUNCTIONS(X)                                                                               \
  X(AllocateCommandBuffers)                                                                                            \
  X(AllocateDescriptorSets)                                                                                            \
  X(AllocateMemory)                                                                                                    \
  X(BeginCommandBuffer)                                                                                                \
  X(BindBufferMemory)                                                                                                  \
  X(BindImageMemory)                                                                                                   \
  X(CmdBeginRendering)                                                                                                 \
  X(CmdBindDescriptorSets)                                                                                             \
  X(CmdBindPipeline)                                                                                                   \
  X(CmdBuildAccelerationStructuresKHR)                                                                                 \
  X(CmdClearColorImage)                                                                                                \
  X(CmdCopyBuffer)                                                                                                     \
  X(CmdCopyBufferToImage)                                                                                              \
  X(CmdCopyImage)                                                                                                      \
  X(CmdDispatch)                                                                                                       \
  X(CmdDraw)                                                                                                           \
  X(CmdEndRendering)                                                                                                   \
  X(CmdPipelineBarrier2)                                                                                               \
  X(CmdPushConstants)                                                                                                  \
  X(CmdResetQueryPool)                                                                                                 \
  X(CmdUpdateBuffer)                                                                                                   \
  X(CmdWriteAccelerationStructuresPropertiesKHR)                                                                       \
  X(CmdWriteTimestamp2)                                                                                                \
  X(CreateAccelerationStructureKHR)                                                                                    \
  X(CreateBuffer)                                                                                                      \
  X(CreateCommandPool)                                                                                                 \
  X(CreateComputePipelines)                                                                                            \
  X(CreateDescriptorPool)                                                                                              \
  X(CreateDescriptorSetLayout)                                                                                         \
  X(CreateFence)                                                                                                       \
  X(CreateGraphicsPipelines)                                                                                           \
  X(CreateImage)                                                                                                       \
  X(CreateImageView)                                                                                                   \
  X(CreatePipelineLayout)                                                                                              \
  X(CreateQueryPool)                                                                                                   \
  X(CreateSampler)                                                                                                     \
  X(CreateSemaphore)                                                                                                   \
  X(CreateShaderModule)                                                                                                \
  X(DestroyAccelerationStructureKHR)                                                                                   \
  X(DestroyBuffer)                                                                                                     \
  X(DestroyCommandPool)                                                                                                \
  X(DestroyDescriptorPool)                                                                                             \
  X(DestroyDescriptorSetLayout)                                                                                        \
  X(DestroyDevice)                                                                                                     \
  X(DestroyFence)                                                                                                      \
  X(DestroyImage)                                                                                                      \
  X(DestroyImageView)                                                                                                  \
  X(DestroyPipeline)                                                                                                   \
  X(DestroyPipelineLayout)                                                                                             \
  X(DestroyQueryPool)                                                                                                  \
  X(DestroySampler)                                                                                                    \
  X(DestroySemaphore)                                                                                                  \
  X(DestroyShaderModule)                                                                                               \
  X(DeviceWaitIdle)                                                                                                    \
  X(EndCommandBuffer)                                                                                                  \
  X(FreeMemory)                                                                                                        \
  X(GetAccelerationStructureBuildSizesKHR)                                                                             \
  X(GetAccelerationStructureDeviceAddressKHR)                                                                          \
  X(GetBufferDeviceAddress)                                                                                            \
  X(GetBufferMemoryRequirements)                                                                                       \
  X(GetDeviceQueue)                                                                                                    \
  X(GetImageMemoryRequirements)                                                                                        \
  X(GetQueryPoolResults)                                                                                               \
  X(MapMemory)                                                                                                         \
  X(QueueSubmit2)                                                                                                      \
  X(ResetFences)                                                                                                       \
  X(UnmapMemory)                                                                                                       \
  X(UpdateDescriptorSets)                                                                                              \
  X(WaitForFences)

struct GpuId {
  std::array<uint8_t, VK_LUID_SIZE> luid{};
  std::array<uint8_t, VK_UUID_SIZE> deviceUuid{};
  std::array<uint8_t, VK_UUID_SIZE> driverUuid{};
  bool hasLuid = false;
  bool hasUuid = false;
};

class Device {
public:
  static std::unique_ptr<Device> create(const GpuId& gpu, std::span<const char* const> shareExtensions, bool validate);
  ~Device();
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

#define X(name) PFN_vk##name name = nullptr;
  FOXHOLLOW_VK_INSTANCE_FUNCTIONS(X)
  FOXHOLLOW_VK_DEVICE_FUNCTIONS(X)
#undef X

  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice handle = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t queueFamily = 0;
  uint32_t scratchAlignment = 0;
  float timestampPeriod = 0.f;
  std::string name;

  template <class Function>
  Function load(const char* function) const {
    return reinterpret_cast<Function>(GetDeviceProcAddr(handle, function));
  }
  bool memory_type(uint32_t bits, VkMemoryPropertyFlags flags, uint32_t& out) const;

private:
  Device() = default;
  bool open_instance(bool validate);
  bool select_gpu(const GpuId& gpu);
  bool open_device(std::span<const char* const> shareExtensions);

  SDL_SharedObject* m_library = nullptr;
  PFN_vkGetInstanceProcAddr m_getInstanceProcAddr = nullptr;
  VkPhysicalDeviceMemoryProperties m_memory{};
  VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
};

bool validation_enabled();
uint32_t validation_errors();

} // namespace foxhollow::vk
