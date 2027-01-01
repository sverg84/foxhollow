#include "foxhollow_vk_frame.hpp"
#include "foxhollow_vk.h"

#include <aurora/gfx.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace foxhollow::vk {
namespace {
namespace gfx = aurora::gfx;

constexpr size_t CommandCount = FrameSlots;
constexpr size_t JobCount = 8;
constexpr uint64_t FenceTimeoutNs = 5'000'000'000;

struct Commands {
  VkCommandBuffer buffer = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
};

enum class Stage : uint8_t {
  Idle,
  InputsOpen,
  OutputsOpen,
};

struct State {
  std::unique_ptr<ShareBackend> backend;
  std::unique_ptr<Device> device;
  std::unique_ptr<ShareSession> session;
  VkCommandPool pool = VK_NULL_HANDLE;
  std::array<Commands, CommandCount> commands;
  size_t nextCommands = 0;
  std::array<FrameJob, JobCount> jobs;
  uint32_t nextJob = 0;
  gfx::EncoderTaskId openTask = gfx::InvalidEncoderTask;
  Stage stage = Stage::Idle;
  uint64_t sessions = 0;
};

State& sState = *new State;
std::atomic_bool sReady = false;

bool check(VkResult result, const char* call) {
  if (result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] %s %d\n", call, result);
    return false;
  }
  return true;
}

void fail(const char* step) {
  if (sReady.exchange(false)) {
    std::fprintf(stderr, "[vk] stopped: %s\n", step);
  }
}

bool wait_commands() {
  std::array<VkFence, CommandCount> fences;
  for (size_t i = 0; i < CommandCount; ++i) {
    fences[i] = sState.commands[i].fence;
  }
  return check(sState.device->WaitForFences(sState.device->handle, CommandCount, fences.data(), VK_TRUE,
                                            FenceTimeoutNs),
               "vkWaitForFences");
}

template <class Action>
bool each_image(ImageFlow flow, Action&& action) {
  bool ok = true;
  for (size_t i = 0; i < sState.session->image_count(); ++i) {
    if (sState.session->image(i).spec.flow == flow) {
      ok &= action(i);
    }
  }
  return ok;
}

void drop_session() {
  if (!sState.session) {
    return;
  }
  wait_commands();
  sState.session.reset();
  sState.stage = Stage::Idle;
}

void open_inputs(const gfx::EncoderTaskContext&, const wgpu::CommandEncoder& encoder, const void* payload, size_t,
                 void*) {
  uint32_t index;
  std::memcpy(&index, payload, sizeof(index));
  const auto& job = sState.jobs[index];
  if (!sReady) {
    return;
  }
  if (!sState.session || !sState.session->matches(job.width, job.height, job.images)) {
    drop_session();
    sState.session = sState.backend->create_session(job.width, job.height, job.images);
    if (sState.session && !sState.session->create_views()) {
      sState.session.reset();
    }
    if (!sState.session) {
      fail("session");
      return;
    }
    ++sState.sessions;
  }
  sState.stage = Stage::InputsOpen;
  size_t source = 0;
  const bool ok = each_image(ImageFlow::ToVulkan, [&](size_t i) {
    if (!sState.session->begin_dawn(i)) {
      return false;
    }
    const wgpu::TexelCopyTextureInfo from{.texture = job.sources[source++]};
    const wgpu::TexelCopyTextureInfo to{.texture = sState.session->image(i).texture};
    const wgpu::Extent3D size{job.width, job.height, 1};
    encoder.CopyTextureToTexture(&from, &to, &size);
    return true;
  });
  if (!ok) {
    fail("inputs");
  }
}

bool run_job(const FrameJob& job) {
  const auto& device = *sState.device;
  const auto slot = static_cast<uint32_t>(sState.nextCommands);
  auto& commands = sState.commands[slot];
  sState.nextCommands = (sState.nextCommands + 1) % CommandCount;
  if (!each_image(ImageFlow::ToVulkan, [](size_t i) { return sState.session->end_dawn(i); })) {
    return false;
  }
  sState.stage = Stage::Idle;
  if (!check(device.WaitForFences(device.handle, 1, &commands.fence, VK_TRUE, FenceTimeoutNs), "vkWaitForFences")) {
    return false;
  }
  const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  if (!check(device.BeginCommandBuffer(commands.buffer, &begin), "vkBeginCommandBuffer")) {
    return false;
  }
  sState.session->acquire(commands.buffer);
  job.record({device, commands.buffer, *sState.session, slot});
  sState.session->release(commands.buffer);
  if (!check(device.EndCommandBuffer(commands.buffer), "vkEndCommandBuffer")) {
    return false;
  }
  const SubmitSync sync = sState.session->take_sync();
  const VkCommandBufferSubmitInfo commandInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                                              .commandBuffer = commands.buffer};
  const VkSubmitInfo2 submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .waitSemaphoreInfoCount = static_cast<uint32_t>(sync.waits.size()),
                             .pWaitSemaphoreInfos = sync.waits.data(),
                             .commandBufferInfoCount = 1,
                             .pCommandBufferInfos = &commandInfo,
                             .signalSemaphoreInfoCount = static_cast<uint32_t>(sync.signals.size()),
                             .pSignalSemaphoreInfos = sync.signals.data()};
  if (!check(device.ResetFences(device.handle, 1, &commands.fence), "vkResetFences") ||
      !check(device.QueueSubmit2(device.queue, 1, &submit, commands.fence), "vkQueueSubmit2")) {
    return false;
  }
  sState.stage = Stage::OutputsOpen;
  return each_image(ImageFlow::FromVulkan, [](size_t i) { return sState.session->begin_dawn(i); });
}

void finish_frame(const gfx::EncoderTaskCompletionContext&, const void* payload, size_t, void*) {
  uint32_t index;
  std::memcpy(&index, payload, sizeof(index));
  if (sReady && sState.stage != Stage::Idle) {
    const auto flow = sState.stage == Stage::InputsOpen ? ImageFlow::ToVulkan : ImageFlow::FromVulkan;
    if (!each_image(flow, [](size_t i) { return sState.session->end_dawn(i); })) {
      fail("outputs");
    }
  }
  sState.stage = Stage::Idle;
  sState.jobs[index] = {};
}

bool want_validation() {
#ifdef NDEBUG
  const char* value = std::getenv("FOXHOLLOW_VK_VALIDATION");
  return value != nullptr && std::strcmp(value, "1") == 0;
#else
  return true;
#endif
}

bool create_commands() {
  const auto& device = *sState.device;
  const VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                         .queueFamilyIndex = device.queueFamily};
  if (!check(device.CreateCommandPool(device.handle, &poolInfo, nullptr, &sState.pool), "vkCreateCommandPool")) {
    return false;
  }
  for (auto& commands : sState.commands) {
    const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                 .commandPool = sState.pool,
                                                 .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                 .commandBufferCount = 1};
    const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if (!check(device.AllocateCommandBuffers(device.handle, &allocation, &commands.buffer),
               "vkAllocateCommandBuffers") ||
        !check(device.CreateFence(device.handle, &fence, nullptr, &commands.fence), "vkCreateFence")) {
      return false;
    }
  }
  return true;
}
} // namespace

const Device* device() { return sReady ? sState.device.get() : nullptr; }

const ShareSession* frame_session() {
  return sReady && sState.stage == Stage::OutputsOpen ? sState.session.get() : nullptr;
}

uint64_t session_count() { return sState.sessions; }

bool submit_frame(FrameJob job) {
  if (!sReady) {
    return false;
  }
  if (sState.openTask == gfx::InvalidEncoderTask) {
    sState.openTask = gfx::register_encoder_task_type(
        {.label = "Foxhollow Vulkan", .callback = open_inputs, .afterSubmit = finish_frame});
  }
  const uint32_t index = sState.nextJob;
  sState.nextJob = (index + 1) % JobCount;
  sState.jobs[index] = std::move(job);
  if (!gfx::push_encoder_task(sState.openTask, &index, sizeof(index))) {
    return false;
  }
  return gfx::split_frame([index] {
    if (sReady && sState.stage == Stage::InputsOpen && !run_job(sState.jobs[index])) {
      fail("submit");
    }
  });
}

void release_session() {
  gfx::synchronize();
  drop_session();
}
} // namespace foxhollow::vk

extern "C" void fhVkInit(void) {
  using namespace foxhollow::vk;
  sState.backend = create_share_backend(gfx::device());
  if (!sState.backend) {
    std::printf("[vk] off\n");
    return;
  }
  sState.device = Device::create(sState.backend->gpu(), sState.backend->extensions(), want_validation());
  if (!sState.device || !sState.backend->attach(*sState.device) || !create_commands()) {
    fhVkShutdown();
    return;
  }
  sReady = true;
}

extern "C" int fhVkReady(void) { return foxhollow::vk::sReady; }

extern "C" void fhVkShutdown(void) {
  using namespace foxhollow::vk;
  gfx::synchronize();
  fhVkCheckSet(0);
  fhVkSceneSet(0);
  sReady = false;
  if (sState.openTask != gfx::InvalidEncoderTask) {
    gfx::unregister_encoder_task_type(sState.openTask);
  }
  if (sState.device) {
    sState.device->DeviceWaitIdle(sState.device->handle);
    sState.session.reset();
    for (const auto& commands : sState.commands) {
      if (commands.fence != VK_NULL_HANDLE) {
        sState.device->DestroyFence(sState.device->handle, commands.fence, nullptr);
      }
    }
    if (sState.pool != VK_NULL_HANDLE) {
      sState.device->DestroyCommandPool(sState.device->handle, sState.pool, nullptr);
    }
  }
  sState = {};
}
