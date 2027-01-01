#include "foxhollow_vk_device.hpp"

#include <SDL3/SDL_loadso.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

namespace foxhollow::vk {
namespace {
#if defined(_WIN32)
constexpr const char* LibraryName = "vulkan-1.dll";
#elif defined(__APPLE__)
constexpr const char* LibraryName = "libvulkan.1.dylib";
#else
constexpr const char* LibraryName = "libvulkan.so.1";
#endif

constexpr const char* ValidationLayer = "VK_LAYER_KHRONOS_validation";
constexpr uint32_t LoggedErrorLimit = 20;

std::atomic_uint32_t sValidationErrors = 0;
std::atomic_bool sValidationEnabled = false;

constexpr std::array RayTracingExtensions{
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,   VK_KHR_RAY_QUERY_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
    VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
};

struct Features {
  VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
  VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rayQuery};
  VkPhysicalDeviceVulkan13Features core13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                          .pNext = &acceleration};
  VkPhysicalDeviceVulkan12Features core12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                          .pNext = &core13};
  VkPhysicalDeviceFeatures2 root{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &core12};

  Features() = default;
  Features(const Features&) = delete;
  Features& operator=(const Features&) = delete;
};

VkBool32 VKAPI_PTR report_validation(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                    const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
  if (sValidationErrors.fetch_add(1) < LoggedErrorLimit) {
    std::fprintf(stderr, "[vk] validation: %s\n", data->pMessage);
    std::fflush(stderr);
  }
  return VK_FALSE;
}

template <class Visitor>
bool visit_required(Features& features, Visitor&& visit) {
  bool ok = true;
  ok &= visit("accelerationStructure", features.acceleration.accelerationStructure);
  ok &= visit("rayQuery", features.rayQuery.rayQuery);
  ok &= visit("bufferDeviceAddress", features.core12.bufferDeviceAddress);
  ok &= visit("descriptorIndexing", features.core12.descriptorIndexing);
  ok &= visit("runtimeDescriptorArray", features.core12.runtimeDescriptorArray);
  ok &= visit("descriptorBindingPartiallyBound", features.core12.descriptorBindingPartiallyBound);
  ok &= visit("shaderSampledImageArrayNonUniformIndexing", features.core12.shaderSampledImageArrayNonUniformIndexing);
  ok &= visit("scalarBlockLayout", features.core12.scalarBlockLayout);
  ok &= visit("timelineSemaphore", features.core12.timelineSemaphore);
  ok &= visit("synchronization2", features.core13.synchronization2);
  ok &= visit("dynamicRendering", features.core13.dynamicRendering);
  ok &= visit("shaderSampledImageArrayDynamicIndexing", features.root.features.shaderSampledImageArrayDynamicIndexing);
  ok &= visit("shaderStorageImageExtendedFormats", features.root.features.shaderStorageImageExtendedFormats);
  return ok;
}
} // namespace

std::unique_ptr<Device> Device::create(const GpuId& gpu, std::span<const char* const> shareExtensions,
                                       bool validate) {
  std::unique_ptr<Device> device{new Device};
  if (!device->open_instance(validate) || !device->select_gpu(gpu) || !device->open_device(shareExtensions)) {
    return nullptr;
  }
  return device;
}

Device::~Device() {
  if (handle != VK_NULL_HANDLE) {
    DeviceWaitIdle(handle);
    DestroyDevice(handle, nullptr);
  }
  if (m_messenger != VK_NULL_HANDLE) {
    const auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        m_getInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    destroy(instance, m_messenger, nullptr);
    std::printf("[vk] validation errors: %u\n", sValidationErrors.load());
  }
  sValidationEnabled = false;
  if (instance != VK_NULL_HANDLE && DestroyInstance != nullptr) {
    DestroyInstance(instance, nullptr);
  }
  if (m_library != nullptr) {
    SDL_UnloadObject(m_library);
  }
}

bool Device::open_instance(bool validate) {
  m_library = SDL_LoadObject(LibraryName);
  if (m_library == nullptr) {
    std::fprintf(stderr, "[vk] missing %s\n", LibraryName);
    return false;
  }
  m_getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_LoadFunction(m_library, "vkGetInstanceProcAddr"));
  if (m_getInstanceProcAddr == nullptr) {
    std::fprintf(stderr, "[vk] missing vkGetInstanceProcAddr\n");
    return false;
  }
  const auto createInstance =
      reinterpret_cast<PFN_vkCreateInstance>(m_getInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
  if (createInstance == nullptr) {
    std::fprintf(stderr, "[vk] missing vkCreateInstance\n");
    return false;
  }
  const VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                      .pApplicationName = "Foxhollow",
                                      .apiVersion = VK_API_VERSION_1_3};
  if (validate) {
    const auto enumerateLayers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
        m_getInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
    uint32_t count = 0;
    enumerateLayers(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    enumerateLayers(&count, layers.data());
    bool found = false;
    for (const auto& layer : layers) {
      found |= std::strcmp(layer.layerName, ValidationLayer) == 0;
    }
    if (!found) {
      std::fprintf(stderr, "[vk] missing %s\n", ValidationLayer);
      validate = false;
    }
  }
  const VkDebugUtilsMessengerCreateInfoEXT messenger{
      .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      .messageSeverity =
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
      .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
      .pfnUserCallback = report_validation};
  constexpr VkBool32 Enabled = VK_TRUE;
  const VkLayerSettingEXT setting{ValidationLayer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &Enabled};
  const VkLayerSettingsCreateInfoEXT settings{.sType = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT,
                                              .pNext = &messenger,
                                              .settingCount = 1,
                                              .pSettings = &setting};
  constexpr std::array Extensions{VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME};
  VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application};
  if (validate) {
    info.pNext = &settings;
    info.enabledLayerCount = 1;
    info.ppEnabledLayerNames = &ValidationLayer;
    info.enabledExtensionCount = static_cast<uint32_t>(Extensions.size());
    info.ppEnabledExtensionNames = Extensions.data();
  }
  if (const VkResult result = createInstance(&info, nullptr, &instance); result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] vkCreateInstance %d\n", result);
    return false;
  }
  bool ok = true;
#define X(function)                                                                                                    \
  function = reinterpret_cast<PFN_vk##function>(m_getInstanceProcAddr(instance, "vk" #function));                      \
  if (function == nullptr) {                                                                                           \
    std::fprintf(stderr, "[vk] missing vk" #function "\n");                                                            \
    ok = false;                                                                                                        \
  }
  FOXHOLLOW_VK_INSTANCE_FUNCTIONS(X)
#undef X
  if (validate) {
    const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        m_getInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    if (create == nullptr || create(instance, &messenger, nullptr, &m_messenger) != VK_SUCCESS) {
      std::fprintf(stderr, "[vk] validation messenger failed\n");
      return false;
    }
    sValidationErrors = 0;
    sValidationEnabled = true;
    std::printf("[vk] validation on\n");
  }
  return ok;
}

bool Device::select_gpu(const GpuId& gpu) {
  uint32_t count = 0;
  EnumeratePhysicalDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> candidates(count);
  if (count == 0 || EnumeratePhysicalDevices(instance, &count, candidates.data()) < VK_SUCCESS) {
    std::fprintf(stderr, "[vk] no gpu\n");
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    VkPhysicalDeviceAccelerationStructurePropertiesKHR acceleration{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceIDProperties id{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, .pNext = &acceleration};
    VkPhysicalDeviceProperties2 properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
    GetPhysicalDeviceProperties2(candidates[i], &properties);
    const bool luid = gpu.hasLuid && id.deviceLUIDValid == VK_TRUE &&
                      std::memcmp(id.deviceLUID, gpu.luid.data(), gpu.luid.size()) == 0;
    const bool uuid = gpu.hasUuid && std::memcmp(id.deviceUUID, gpu.deviceUuid.data(), gpu.deviceUuid.size()) == 0 &&
                      std::memcmp(id.driverUUID, gpu.driverUuid.data(), gpu.driverUuid.size()) == 0;
    if (!luid && !uuid) {
      continue;
    }
    name = properties.properties.deviceName;
    if (properties.properties.apiVersion < VK_API_VERSION_1_3) {
      std::fprintf(stderr, "[vk] %s: Vulkan 1.3 missing\n", name.c_str());
      return false;
    }
    physical = candidates[i];
    scratchAlignment = acceleration.minAccelerationStructureScratchOffsetAlignment;
    timestampPeriod = properties.properties.limits.timestampPeriod;
    GetPhysicalDeviceMemoryProperties(physical, &m_memory);
    return true;
  }
  std::fprintf(stderr, "[vk] no matching gpu\n");
  return false;
}

bool Device::open_device(std::span<const char* const> shareExtensions) {
  std::vector<const char*> extensions(RayTracingExtensions.begin(), RayTracingExtensions.end());
  extensions.insert(extensions.end(), shareExtensions.begin(), shareExtensions.end());
  uint32_t count = 0;
  EnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  EnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data());
  bool ok = true;
  for (const char* extension : extensions) {
    bool found = false;
    for (const auto& candidate : available) {
      found |= std::strcmp(candidate.extensionName, extension) == 0;
    }
    if (!found) {
      std::fprintf(stderr, "[vk] %s: %s missing\n", name.c_str(), extension);
      ok = false;
    }
  }
  if (!ok) {
    return false;
  }

  Features supported;
  GetPhysicalDeviceFeatures2(physical, &supported.root);
  ok = visit_required(supported, [this](const char* feature, VkBool32& value) {
    if (value != VK_TRUE) {
      std::fprintf(stderr, "[vk] %s: %s missing\n", name.c_str(), feature);
    }
    return value == VK_TRUE;
  });
  if (!ok) {
    return false;
  }
  Features enabled;
  visit_required(enabled, [](const char*, VkBool32& value) {
    value = VK_TRUE;
    return true;
  });

  GetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  GetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
  constexpr VkQueueFlags QueueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
  queueFamily = count;
  for (uint32_t i = 0; i < count && queueFamily == count; ++i) {
    if ((families[i].queueFlags & QueueFlags) == QueueFlags) {
      queueFamily = i;
    }
  }
  if (queueFamily == count) {
    std::fprintf(stderr, "[vk] %s: no queue\n", name.c_str());
    return false;
  }

  constexpr float Priority = 1.f;
  const VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                          .queueFamilyIndex = queueFamily,
                                          .queueCount = 1,
                                          .pQueuePriorities = &Priority};
  const VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enabled.root,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queueInfo,
                                .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
                                .ppEnabledExtensionNames = extensions.data()};
  if (const VkResult result = CreateDevice(physical, &info, nullptr, &handle); result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] vkCreateDevice %d\n", result);
    handle = VK_NULL_HANDLE;
    return false;
  }
  uint32_t loaded = 0;
#define X(function)                                                                                                    \
  function = load<PFN_vk##function>("vk" #function);                                                                   \
  if (function == nullptr) {                                                                                           \
    std::fprintf(stderr, "[vk] missing vk" #function "\n");                                                            \
    ok = false;                                                                                                        \
  } else {                                                                                                             \
    ++loaded;                                                                                                          \
  }
  FOXHOLLOW_VK_DEVICE_FUNCTIONS(X)
#undef X
  if (!ok) {
    if (DestroyDevice == nullptr || DeviceWaitIdle == nullptr) {
      handle = VK_NULL_HANDLE;
    }
    return false;
  }
  GetDeviceQueue(handle, queueFamily, 0, &queue);
  std::printf("[vk] %s: %zu extensions, %u functions\n", name.c_str(), extensions.size(), loaded);
  return true;
}

bool Device::memory_type(uint32_t bits, VkMemoryPropertyFlags flags, uint32_t& out) const {
  for (uint32_t i = 0; i < m_memory.memoryTypeCount; ++i) {
    if ((bits & (1u << i)) != 0 && (m_memory.memoryTypes[i].propertyFlags & flags) == flags) {
      out = i;
      return true;
    }
  }
  return false;
}

bool validation_enabled() { return sValidationEnabled; }

uint32_t validation_errors() { return sValidationErrors; }

} // namespace foxhollow::vk
