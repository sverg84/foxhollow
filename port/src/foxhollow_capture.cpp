#include "foxhollow_test.h"

#include <SDL3/SDL.h>
#include <aurora/gfx.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
namespace gfx = aurora::gfx;

enum class State { Idle, Requested, Pending, Ready, Failed };

struct Capture {
  std::string path;
  wgpu::Texture texture;
  wgpu::Buffer buffer;
  wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  std::vector<uint8_t> pixels;
};

Capture sCapture;
std::atomic<State> sState{State::Idle};
gfx::EncoderTaskId sTask = gfx::InvalidEncoderTask;

void encode(const gfx::EncoderTaskContext& context, const wgpu::CommandEncoder& cmd, const void*, size_t, void*) {
  const wgpu::BufferDescriptor descriptor{
      .label = "Foxhollow capture",
      .usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead,
      .size = static_cast<uint64_t>(sCapture.stride) * sCapture.height,
  };
  sCapture.buffer = context.device.CreateBuffer(&descriptor);
  const wgpu::TexelCopyTextureInfo source{.texture = sCapture.texture};
  const wgpu::TexelCopyBufferInfo target{
      .layout = {.bytesPerRow = sCapture.stride, .rowsPerImage = sCapture.height},
      .buffer = sCapture.buffer,
  };
  const wgpu::Extent3D size{.width = sCapture.width, .height = sCapture.height, .depthOrArrayLayers = 1};
  cmd.CopyTextureToBuffer(&source, &target, &size);
}

void after_submit(const gfx::EncoderTaskCompletionContext&, const void*, size_t, void*) {
  const size_t bytes = static_cast<size_t>(sCapture.stride) * sCapture.height;
  sCapture.buffer.MapAsync(wgpu::MapMode::Read, 0, bytes, wgpu::CallbackMode::AllowSpontaneous,
                           [bytes](wgpu::MapAsyncStatus status, wgpu::StringView) {
                             const void* data = status == wgpu::MapAsyncStatus::Success
                                                    ? sCapture.buffer.GetConstMappedRange(0, bytes)
                                                    : nullptr;
                             if (data == nullptr) {
                               sState.store(State::Failed);
                               return;
                             }
                             sCapture.pixels.resize(bytes);
                             std::memcpy(sCapture.pixels.data(), data, bytes);
                             sCapture.buffer.Unmap();
                             sState.store(State::Ready);
                           });
}

bool save() {
  const bool bgra = sCapture.format == wgpu::TextureFormat::BGRA8Unorm;
  for (size_t i = 3; i < sCapture.pixels.size(); i += 4) {
    sCapture.pixels[i] = 255;
  }
  SDL_Surface* surface = SDL_CreateSurfaceFrom(
      static_cast<int>(sCapture.width), static_cast<int>(sCapture.height),
      bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32, sCapture.pixels.data(), static_cast<int>(sCapture.stride));
  if (surface == nullptr) {
    return false;
  }
  const bool saved = SDL_SavePNG(surface, sCapture.path.c_str());
  SDL_DestroySurface(surface);
  return saved;
}

void reset() {
  sCapture = {};
  sState.store(State::Idle);
}
} // namespace

extern "C" int fhCaptureRequest(const char* path) {
  if (sState.load() != State::Idle) {
    return 0;
  }
  sCapture = {};
  sCapture.path = path;
  sState.store(State::Requested);
  return 1;
}

extern "C" void fhCaptureFrame(void) {
  if (sState.load() != State::Requested) {
    return;
  }
  if (sTask == gfx::InvalidEncoderTask) {
    sTask = gfx::register_encoder_task_type(
        {.label = "Foxhollow capture", .callback = encode, .afterSubmit = after_submit});
  }
  gfx::ResolvedTargets targets;
  if (!gfx::resolve_pass({.color = true}, targets) || !targets.colorTexture) {
    sState.store(State::Failed);
    return;
  }
  if (targets.colorFormat != wgpu::TextureFormat::BGRA8Unorm && targets.colorFormat != wgpu::TextureFormat::RGBA8Unorm) {
    std::fprintf(stderr, "[test] capture does not support color format %u\n",
                 static_cast<unsigned>(targets.colorFormat));
    sState.store(State::Failed);
    return;
  }
  sCapture.texture = targets.colorTexture;
  sCapture.format = targets.colorFormat;
  sCapture.width = targets.width;
  sCapture.height = targets.height;
  sCapture.stride = (targets.width * 4 + 255) & ~255u;
  sState.store(State::Pending);
  if (!gfx::push_encoder_task(sTask, nullptr, 0)) {
    sState.store(State::Failed);
  }
}

extern "C" FhCaptureStatus fhCapturePoll(void) {
  switch (sState.load()) {
  case State::Ready: {
    const bool saved = save();
    if (!saved) {
      std::fprintf(stderr, "[test] could not write %s: %s\n", sCapture.path.c_str(), SDL_GetError());
    }
    reset();
    return saved ? FH_CAPTURE_DONE : FH_CAPTURE_FAILED;
  }
  case State::Failed:
    reset();
    return FH_CAPTURE_FAILED;
  default:
    return FH_CAPTURE_BUSY;
  }
}
