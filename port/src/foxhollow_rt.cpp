#include "foxhollow_rt.h"

#include "foxhollow_audit.h"
#include "foxhollow_config.h"
#include "foxhollow_rt_masks.hpp"
#include "foxhollow_settings.h"

#include <SDL3/SDL.h>
#include <aurora/gfx.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

extern "C" int fhKeyboardCaptured(void);

namespace {
namespace gfx = aurora::gfx;

constexpr float OutdoorFadeRate = 0.05f;

struct Toggle {
  SDL_Scancode key;
  FhSettingId setting;
  bool wasDown = false;
};

std::array sToggles{Toggle{SDL_SCANCODE_F9, FH_SETTING_RT_SHADOWS}, Toggle{SDL_SCANCODE_F10, FH_SETTING_RT_LIGHTS}};
std::array<float, 3> sSun{};
float sSunElevation;
bool sEnclosed = false;
float sOutdoorFade = 1.f;
float sSunShadowScale = 1.f;
wgpu::TextureView sSkyDepth;
wgpu::Texture& sSkyTexture = *new wgpu::Texture;

void update_toggle(Toggle& toggle) {
  int count = 0;
  const bool* keys = SDL_GetKeyboardState(&count);
  const bool down = keys != nullptr && count > toggle.key && keys[toggle.key];
  if (down && !toggle.wasDown && !fhKeyboardCaptured() && fhRtHardware() != 0) {
    const bool enabled = fhSettingValue(toggle.setting) == 0.f;
    fhSettingChange(toggle.setting, enabled ? 1.f : 0.f);
    fhSettingsWrite();
    std::printf("foxhollow: ray-traced %s %s\n", fhSettingInfo(toggle.setting)->key, enabled ? "on" : "off");
  }
  toggle.wasDown = down;
}

float smoothstep(float lo, float hi, float value) {
  const float t = std::clamp((value - lo) / (hi - lo), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}
} // namespace

wgpu::TextureView foxhollow::rt::sky_depth() { return sSkyDepth; }

wgpu::Texture foxhollow::rt::sky_texture() { return sSkyTexture; }

extern "C" {

void fhRtUpdateToggles(void) {
  for (auto& toggle : sToggles) {
    update_toggle(toggle);
  }
}

void fhRtSetSunDirection(float x, float y, float z, float elevation) {
  const float length = std::sqrt(x * x + y * y + z * z);
  sSun = length > 0.f ? std::array{x / length, y / length, z / length} : std::array<float, 3>{};
  sSunElevation = elevation;
}

void fhRtSetEnclosed(int enclosed) { sEnclosed = enclosed != 0; }

int fhRtEnclosed(void) { return sEnclosed; }

int fhRtShadows(void) { return fhConfigRtShadows() != 0 && fhRtHardware() != 0 && sSunElevation > 0.f; }

void fhRtCaptureSky(void) {
  sSkyDepth = nullptr;
  sSkyTexture = nullptr;
  gfx::ResolvedTargets targets;
  if ((fhRtShadows() || fhRtAmbient() || fhAuditActive()) && gfx::resolve_pass({.color = false, .depth = true}, targets)) {
    sSkyDepth = targets.depth;
    sSkyTexture = targets.depthTexture;
  }
}

float fhRtShadowStrength(int outdoors) {
  sOutdoorFade += ((outdoors != 0 ? 1.f : 0.f) - sOutdoorFade) * OutdoorFadeRate;
  return fhConfigRtShadowStrength() * smoothstep(0.02f, 0.15f, sSunElevation) * sOutdoorFade;
}

void fhRtSetSunShadowScale(float scale) { sSunShadowScale = scale; }

float fhRtSunShadowScale(void) { return sSunShadowScale; }

float fhRtSunPresence(void) { return smoothstep(0.02f, 0.15f, sSunElevation) * sOutdoorFade; }

void fhRtSunDirection(float* out) { std::ranges::copy(sSun, out); }
}
