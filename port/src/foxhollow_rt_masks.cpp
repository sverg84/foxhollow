#include "foxhollow_audit.h"
#include "foxhollow_audit.hpp"
#include "foxhollow_config.h"
#include "foxhollow_rt.h"
#include "foxhollow_rt_masks.hpp"
#include "foxhollow_vk.h"
#include "foxhollow_vk_scene.hpp"

#include <aurora/gfx.hpp>
#include <aurora/gx_capture.hpp>
#include <dolphin/gx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <numbers>

namespace {
namespace gfx = aurora::gfx;
namespace vk = foxhollow::vk;

constexpr size_t RetainedFrames = 16;
constexpr size_t ShadowImage = 1;
constexpr size_t AmbientImage = 2;
constexpr size_t ReflectionImage = 3;
constexpr size_t WaterImage = 4;
constexpr uint32_t LightReferenceRays = 16;
constexpr uint16_t WaterTextureWidth = 640;
constexpr uint16_t WaterTextureHeight = 480;
constexpr uint32_t AmbientRays = 1;
constexpr uint32_t ShowShadow = 1;
constexpr uint32_t ShowAmbient = 2;
constexpr uint32_t ShowReflection = 3;
constexpr uint32_t ShowLights = 4;
constexpr uint32_t ShadeLight = 1;
constexpr uint32_t ShadeSun = 2;
constexpr uint32_t ShadeDirect = 4;
constexpr uint32_t ShowMirror = 8;
constexpr uint32_t ShowNormals = 16;
constexpr uint32_t ReferenceRays = 64;
constexpr float MinimumStrength = 0.001f;
constexpr float CharacterStrength = 1.8f;

enum DebugView : int {
  DebugMask = 1,
  DebugLights = 2,
  DebugMatch = 3,
  DebugReference = 4,
  DebugRaw = 5,
  DebugReferenceMask = 6,
  DebugRawMask = 7,
  DebugAmbient = 8,
  DebugAmbientReference = 9,
  DebugAmbientRaw = 10,
  DebugReflection = 11,
  DebugReflectionUnlit = 12,
  DebugReflectionNoSun = 13,
  DebugReflectionMatch = 14,
  DebugWaterMirror = 15,
  DebugWaterNormals = 16,
  DebugLightRaw = 17,
  DebugLightReference = 18,
};

constexpr const char* ShaderSource = R"(
struct Params {
  fog_color: vec4f,
  fog_range: vec2f,
  depth: vec2f,
  strength: f32,
  ambient_share: f32,
  ambient_intensity: f32,
  has_sky: u32,
  show_mask: u32,
  has_reflection: u32,
  has_lights: u32,
}

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var scene_depth: texture_2d<f32>;
@group(0) @binding(2) var sky_depth: texture_2d<f32>;
@group(0) @binding(3) var shadow_mask: texture_2d<f32>;
@group(0) @binding(4) var ambient_mask: texture_2d<f32>;
@group(0) @binding(5) var reflection: texture_2d<f32>;
@group(0) @binding(6) var scene_color: texture_2d<f32>;
@group(0) @binding(7) var lights: texture_2d<f32>;

@vertex fn vs_main(@builtin(vertex_index) index: u32) -> @builtin(position) vec4f {
  return vec4f(vec2f(f32((index << 1u) & 2u), f32(index & 2u)) * 2.0 - 1.0, 0.5, 1.0);
}

@fragment fn fs_main(@builtin(position) position: vec4f) -> @location(0) vec4f {
  let pixel = vec2i(position.xy);
  let depth = textureLoad(scene_depth, pixel, 0).x;
  let reflected = select(vec4f(0.0), textureLoad(reflection, pixel, 0), params.has_reflection != 0u);
  if (params.show_mask == 3u) {
    return vec4f(reflected.rgb, 0.0);
  }
  if (depth <= 1e-7 || (params.has_sky != 0u && depth == textureLoad(sky_depth, pixel, 0).x)) {
    return vec4f(0.0, 0.0, 0.0, 1.0);
  }
  let visible = textureLoad(shadow_mask, pixel, 0).x;
  let ambient = textureLoad(ambient_mask, pixel, 0).x;
  if (params.show_mask == 1u || params.show_mask == 2u) {
    return vec4f(mix(vec3f(0.1, 0.1, 0.4), vec3f(1.0), select(visible, ambient, params.show_mask == 2u)), 0.0);
  }
  let distance = params.depth.y / (params.depth.x - depth);
  let fog = 1.0 - exp2(-8.0 * clamp((distance - params.fog_range.x) * params.fog_range.y, 0.0, 1.0));
  let direct = 1.0 - params.strength * (1.0 - visible);
  let share = min(params.ambient_share / max(direct, 1e-4), 1.0);
  let strength = 1.0 - direct * (1.0 - share * (1.0 - pow(ambient, params.ambient_intensity)));
  let kept = 1.0 - reflected.a * reflected.a;
  let light = select(vec4f(0.0, 0.0, 0.0, 1.0), textureLoad(lights, pixel, 0), params.has_lights != 0u);
  let haze = params.fog_color.rgb * fog;
  let clear = 1.0 - fog;
  let base = clamp((textureLoad(scene_color, pixel, 0).rgb - haze) / max(clear, 0.05), vec3f(0.0), vec3f(1.0));
  let brightest = max(base.r, max(base.g, base.b));
  let own = select(base, max(base, vec3f(brightest * 0.5)), params.has_lights == 2u);
  let albedo = own * min(0.7 / max(brightest, 1e-3), 3.0);
  let added = light.rgb * albedo * clear;
  if (params.show_mask == 4u) {
    return vec4f(added, 0.0);
  }
  let remaining = (1.0 - strength) * light.a;
  return vec4f((haze * (1.0 - remaining) + added) * kept + reflected.rgb * reflected.a, remaining * kept);
}
)";

struct Params {
  std::array<float, 4> fogColor{};
  std::array<float, 2> fogRange{};
  std::array<float, 2> depth{};
  float strength = 0.f;
  float ambientShare = 1.f;
  float ambientIntensity = 1.f;
  uint32_t hasSky = 0;
  uint32_t showMask = 0;
  uint32_t hasReflection = 0;
  uint32_t hasLights = 0;
  uint32_t pad = 0;
};

struct Payload {
  uint64_t id = 0;
  gfx::Range params;
  uint32_t lightImage = 0;
};

struct FrameEntry {
  uint64_t id = 0;
  wgpu::TextureView depth;
  wgpu::TextureView sky;
  wgpu::TextureView color;
};

std::mutex sMutex;
std::deque<FrameEntry>& sFrames = *new std::deque<FrameEntry>;
uint64_t sFrameId;
gfx::DrawTypeId sDrawType = gfx::InvalidDrawType;
wgpu::RenderPipeline& sPipeline = *new wgpu::RenderPipeline;
wgpu::BindGroupLayout& sLayout = *new wgpu::BindGroupLayout;
uint64_t sPipelineKey;
gfx::EncoderTaskId sWaterTask = gfx::InvalidEncoderTask;
std::array<wgpu::Texture, RetainedFrames>& sWaterTextures = *new std::array<wgpu::Texture, RetainedFrames>;
uint32_t sWaterFrame;
bool sWaterReady;
alignas(32) constexpr std::array<uint8_t, 32> WaterKey{};

void create_pipeline(const gfx::DrawContext& context) {
  wgpu::ShaderSourceWGSL source;
  source.code = ShaderSource;
  const wgpu::ShaderModuleDescriptor moduleDescriptor{.nextInChain = &source, .label = "Foxhollow masks"};
  const auto module = context.device.CreateShaderModule(&moduleDescriptor);
  std::array<wgpu::BindGroupLayoutEntry, 8> entries{};
  for (uint32_t i = 0; i < entries.size(); ++i) {
    entries[i].binding = i;
    entries[i].visibility = wgpu::ShaderStage::Fragment;
    if (i != 0) {
      entries[i].texture.sampleType = wgpu::TextureSampleType::UnfilterableFloat;
      entries[i].texture.viewDimension = wgpu::TextureViewDimension::e2D;
    }
  }
  entries[0].buffer.type = wgpu::BufferBindingType::Uniform;
  const wgpu::BindGroupLayoutDescriptor layoutDescriptor{
      .label = "Foxhollow masks", .entryCount = entries.size(), .entries = entries.data()};
  sLayout = context.device.CreateBindGroupLayout(&layoutDescriptor);
  const wgpu::PipelineLayoutDescriptor pipelineLayout{.bindGroupLayoutCount = 1, .bindGroupLayouts = &sLayout};

  const wgpu::BlendState blend{
      .color = {.operation = wgpu::BlendOperation::Add,
                .srcFactor = wgpu::BlendFactor::One,
                .dstFactor = wgpu::BlendFactor::SrcAlpha},
      .alpha = {.operation = wgpu::BlendOperation::Add,
                .srcFactor = wgpu::BlendFactor::Zero,
                .dstFactor = wgpu::BlendFactor::One},
  };
  std::vector<wgpu::ColorTargetState> targets(context.layout.colorAttachmentCount);
  for (size_t i = 0; i < targets.size(); ++i) {
    targets[i].format = context.layout.colorAttachments[i].format;
    targets[i].writeMask = i == 0 ? wgpu::ColorWriteMask::All : wgpu::ColorWriteMask::None;
  }
  targets[0].blend = &blend;
  const wgpu::FragmentState fragment{
      .module = module, .entryPoint = "fs_main", .targetCount = targets.size(), .targets = targets.data()};
  wgpu::DepthStencilState depthStencil;
  depthStencil.format = context.layout.depthStencilFormat;
  depthStencil.depthWriteEnabled = wgpu::OptionalBool::False;
  depthStencil.depthCompare = wgpu::CompareFunction::Always;
  wgpu::RenderPipelineDescriptor descriptor;
  descriptor.label = "Foxhollow masks";
  descriptor.layout = context.device.CreatePipelineLayout(&pipelineLayout);
  descriptor.vertex.module = module;
  descriptor.vertex.entryPoint = "vs_main";
  descriptor.depthStencil =
      context.layout.depthStencilFormat == wgpu::TextureFormat::Undefined ? nullptr : &depthStencil;
  descriptor.multisample.count = context.layout.sampleCount;
  descriptor.fragment = &fragment;
  sPipeline = context.device.CreateRenderPipeline(&descriptor);
  sPipelineKey = context.layout.key;
}

void draw_masks(const gfx::DrawContext& context, const wgpu::RenderPassEncoder& pass, const void* data, size_t size,
                  void*) {
  Payload payload;
  if (size != sizeof(payload)) {
    return;
  }
  std::memcpy(&payload, data, sizeof(payload));
  FrameEntry frame;
  {
    std::lock_guard lock{sMutex};
    const auto it = std::ranges::find(sFrames, payload.id, &FrameEntry::id);
    if (it != sFrames.end()) {
      frame = *it;
    }
  }
  const vk::ShareSession* session = vk::frame_session();
  if (!frame.depth || session == nullptr || session->image_count() <= std::max<size_t>(AmbientImage, payload.lightImage)) {
    return;
  }
  if (!sPipeline || sPipelineKey != context.layout.key) {
    create_pipeline(context);
  }
  std::array<wgpu::BindGroupEntry, 8> entries{};
  for (uint32_t i = 0; i < entries.size(); ++i) {
    entries[i].binding = i;
  }
  entries[0].buffer = context.uniformBuffer;
  entries[0].offset = payload.params.offset;
  entries[0].size = sizeof(Params);
  entries[1].textureView = frame.depth;
  entries[2].textureView = frame.sky;
  entries[3].textureView = session->image(ShadowImage).texture.CreateView();
  entries[4].textureView = session->image(AmbientImage).texture.CreateView();
  entries[5].textureView =
      session->image(session->image_count() > ReflectionImage ? ReflectionImage : AmbientImage).texture.CreateView();
  entries[6].textureView = frame.color ? frame.color : frame.depth;
  entries[7].textureView =
      session->image(payload.lightImage != 0 ? payload.lightImage : AmbientImage).texture.CreateView();
  const wgpu::BindGroupDescriptor descriptor{
      .label = "Foxhollow masks", .layout = sLayout, .entryCount = entries.size(), .entries = entries.data()};
  const auto bindGroup = context.device.CreateBindGroup(&descriptor);
  pass.SetPipeline(sPipeline);
  pass.SetBindGroup(0, bindGroup);
  pass.Draw(3);
}

void copy_water(const gfx::EncoderTaskContext&, const wgpu::CommandEncoder& encoder, const void* payload, size_t,
                void*) {
  uint32_t index;
  std::memcpy(&index, payload, sizeof(index));
  const vk::ShareSession* session = vk::frame_session();
  const auto texture = std::exchange(sWaterTextures[index], nullptr);
  if (session == nullptr || session->image_count() <= WaterImage || texture.GetWidth() != session->width() ||
      texture.GetHeight() != session->height()) {
    return;
  }
  const wgpu::TexelCopyTextureInfo from{.texture = session->image(WaterImage).texture};
  const wgpu::TexelCopyTextureInfo to{.texture = texture};
  const wgpu::Extent3D size{session->width(), session->height(), 1};
  encoder.CopyTextureToTexture(&from, &to, &size);
}

bool share_water(uint32_t width, uint32_t height) {
  if (sWaterTask == gfx::InvalidEncoderTask) {
    sWaterTask = gfx::register_encoder_task_type({.label = "Foxhollow water", .callback = copy_water});
  }
  const uint32_t index = sWaterFrame++ % RetainedFrames;
  sWaterTextures[index] = aurora::gx::screen_texture(WaterKey.data(), width, height);
  return gfx::push_encoder_task(sWaterTask, &index, sizeof(index));
}

vk::MaskView reflection_view(const vk::MaskView& base, const FhRtView* view, float shadowStrength) {
  vk::MaskView mask = base;
  mask.shadowStrength = shadowStrength;
  mask.fogColor = {view->fogColor[0], view->fogColor[1], view->fogColor[2]};
  mask.fogRange = {view->fogStart, view->fogEnd > view->fogStart ? 1.f / (view->fogEnd - view->fogStart) : 0.f};
  mask.shading = ShadeLight | ShadeSun;
  fhRtSunDirection(mask.sun.data());
  return mask;
}

vk::Mask audit_mask() {
  switch (foxhollow::audit::kind()) {
  case vk::AuditKind::Shadow:
    return vk::Mask::Shadow;
  case vk::AuditKind::Lights:
    return vk::Mask::Light;
  case vk::AuditKind::Ambient:
  case vk::AuditKind::Open:
  case vk::AuditKind::Closed:
    return vk::Mask::Ambient;
  case vk::AuditKind::Water:
    return vk::Mask::Water;
  default:
    return vk::Mask::Reflection;
  }
}
} // namespace

extern "C" int fhRtWater(void) { return fhConfigRtWater() != 0 && fhRtHardware() != 0; }

extern "C" int fhRtLoadWater(int map) {
  if (!sWaterReady || fhRtWaterDrawn() == 0) {
    return 0;
  }
  GXTexObj object;
  GXInitTexObj(&object, WaterKey.data(), WaterTextureWidth, WaterTextureHeight, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP,
               GX_FALSE);
  GXLoadTexObj(&object, static_cast<GXTexMapID>(map));
  return 1;
}

extern "C" int fhRtHardware(void) { return fhConfigRtHardware() != 0 && fhVkReady() != 0; }

extern "C" int fhRtAmbient(void) { return fhConfigRtAmbient() != 0 && fhRtHardware() != 0; }

extern "C" int fhRtReflections(void) { return fhConfigRtReflections() != 0 && fhRtHardware() != 0; }

extern "C" int fhRtLights(void) { return fhConfigRtLights() != 0 && fhRtHardware() != 0; }

extern "C" void fhRtDrawMasks(const FhRtView* view, int outdoors, int shadows, int lights) {
  fhAuditEndScene();
  sWaterReady = false;
  const bool auditing = foxhollow::audit::wanted();
  const int debug = fhConfigRtDebug();
  const bool showShadow =
      debug == DebugMask || debug == DebugMatch || debug == DebugReferenceMask || debug == DebugRawMask;
  const bool showAmbient = debug >= DebugAmbient && debug <= DebugAmbientRaw;
  const float strength = shadows != 0 ? fhRtShadowStrength(outdoors) : 0.f;
  const float fullStrength = std::min(strength * CharacterStrength, std::max(strength, 1.f));
  const bool drawShadow = shadows != 0 && (strength > MinimumStrength || showShadow);
  const bool drawAmbient = fhRtAmbient() != 0;
  const bool drawReflection = fhRtReflectionsDrawn() != 0;
  const bool showReflection = drawReflection && (debug == DebugReflection || debug == DebugReflectionMatch);
  const bool drawWater = fhRtWaterDrawn() != 0;
  const bool drawLight = lights != 0;
  const bool drawLava = drawLight && fhVkSceneLava() != 0;
  if (!drawShadow && !drawAmbient && !drawReflection && !drawWater && !drawLight) {
    return;
  }
  gfx::ResolvedTargets targets;
  if (!gfx::resolve_pass({.color = drawLight || auditing, .depth = true}, targets) || !targets.depthTexture ||
      ((drawLight || auditing) && !targets.colorTexture)) {
    return;
  }
  const vk::MaskView base{
      .projection = {view->projection[0][0], view->projection[0][2], view->projection[1][1], view->projection[1][2]},
      .depth = {view->projection[2][2], view->projection[2][3]}};
  vk::MaskViews masks;
  if (drawShadow) {
    const bool reference = debug == DebugReference || debug == DebugReferenceMask;
    const bool raw = debug == DebugRaw || debug == DebugRawMask;
    auto& mask = masks[static_cast<size_t>(vk::Mask::Shadow)].emplace(base);
    mask.sunSize = std::tan(fhConfigRtSunSize() * std::numbers::pi_v<float> / 180.f);
    mask.rays = debug == DebugMatch ? 0u : reference ? ReferenceRays : 1u;
    mask.filtered = debug != DebugMatch && !reference && !raw && fhConfigRtSunSize() > 0.f;
    mask.baseShade = showShadow || fullStrength <= 0.f ? 1.f : strength / fullStrength;
    fhRtSunDirection(mask.sun.data());
  }
  if (drawAmbient) {
    auto& mask = masks[static_cast<size_t>(vk::Mask::Ambient)].emplace(base);
    mask.rays = debug == DebugAmbientReference ? ReferenceRays : AmbientRays;
    mask.filtered = debug != DebugAmbientReference && debug != DebugAmbientRaw;
    mask.radius = fhConfigRtAmbientRadius();
  }
  if (drawReflection) {
    auto& mask = masks[static_cast<size_t>(vk::Mask::Reflection)].emplace(
        reflection_view(base, view, drawShadow ? strength : 0.f));
    mask.intensity = fhConfigRtReflectionIntensity();
    mask.fresnel = fhConfigRtReflectionFresnel();
    mask.shading = debug == DebugReflectionUnlit   ? 0u
                   : debug == DebugReflectionNoSun ? ShadeLight
                   : debug == DebugReflectionMatch ? ShadeLight | ShadeSun | ShadeDirect
                                                   : ShadeLight | ShadeSun;
  }
  if (drawWater) {
    auto& mask =
        masks[static_cast<size_t>(vk::Mask::Water)].emplace(reflection_view(base, view, drawShadow ? strength : 0.f));
    mask.intensity = fhConfigRtWaterIntensity();
    mask.fresnel = fhConfigRtWaterFresnel();
    mask.shading |= debug == DebugWaterMirror ? ShowMirror : debug == DebugWaterNormals ? ShowNormals : 0u;
  }
  if (drawLight) {
    auto& mask = masks[static_cast<size_t>(vk::Mask::Light)].emplace(base);
    mask.rays = debug == DebugLightReference ? LightReferenceRays : 1u;
    mask.filtered = debug != DebugLightReference && debug != DebugLightRaw;
    if (drawLava) {
      masks[static_cast<size_t>(vk::Mask::Lava)] = mask;
    }
  }
  vk::MaskImages outputs{ShadowImage, AmbientImage};
  std::vector<vk::ImageSpec> images{{wgpu::TextureFormat::R32Float, vk::ImageFlow::ToVulkan},
                                    {wgpu::TextureFormat::R8Unorm, vk::ImageFlow::FromVulkan},
                                    {wgpu::TextureFormat::R8Unorm, vk::ImageFlow::FromVulkan}};
  if (fhRtReflections() != 0 || fhRtWater() != 0) {
    images.push_back({wgpu::TextureFormat::RGBA8Unorm, vk::ImageFlow::FromVulkan});
    images.push_back({wgpu::TextureFormat::RGBA8Unorm, vk::ImageFlow::FromVulkan});
    outputs[static_cast<size_t>(vk::Mask::Reflection)] = ReflectionImage;
    outputs[static_cast<size_t>(vk::Mask::Water)] = WaterImage;
  }
  if (fhRtLights() != 0) {
    outputs[static_cast<size_t>(vk::Mask::Light)] = static_cast<uint32_t>(images.size());
    images.push_back({wgpu::TextureFormat::RGBA16Float, vk::ImageFlow::FromVulkan});
  }
  std::vector<wgpu::Texture> sources{targets.depthTexture};
  std::optional<vk::AuditStep> step;
  if (auditing) {
    const auto skyTexture = foxhollow::rt::sky_texture();
    step.emplace();
    step->header.hasSky = skyTexture ? 1u : 0u;
    step->colorImage = static_cast<uint32_t>(images.size());
    images.push_back({targets.colorFormat, vk::ImageFlow::ToVulkan});
    sources.push_back(targets.colorTexture);
    step->skyImage = static_cast<uint32_t>(images.size());
    images.push_back({wgpu::TextureFormat::R32Float, vk::ImageFlow::ToVulkan});
    sources.push_back(skyTexture ? skyTexture : targets.depthTexture);
    step->mask = audit_mask();
    auto audited = masks[static_cast<size_t>(step->mask)];
    if (foxhollow::audit::kind() == vk::AuditKind::Primary) {
      audited = reflection_view(base, view, 0.f);
      audited->shading = ShadeLight;
    }
    if (!audited || !foxhollow::audit::take_step(*step)) {
      step.reset();
    } else {
      step->view = *audited;
    }
  }
  auto record = vk::take_masks(masks, outputs, step);
  if (!record || !vk::submit_frame({.width = targets.width,
                                    .height = targets.height,
                                    .images = std::move(images),
                                    .sources = std::move(sources),
                                    .record = std::move(record)})) {
    return;
  }
  sWaterReady = drawWater && share_water(targets.width, targets.height);
  if (!drawShadow && !drawAmbient && !drawReflection && !drawLight) {
    return;
  }

  if (sDrawType == gfx::InvalidDrawType) {
    sDrawType = gfx::register_draw_type({.label = "Foxhollow masks", .draw = draw_masks});
  }
  const auto sky = foxhollow::rt::sky_depth();
  Params params{.fogColor = {view->fogColor[0], view->fogColor[1], view->fogColor[2], 1.f},
                .fogRange = {view->fogStart, view->fogEnd > view->fogStart ? 1.f / (view->fogEnd - view->fogStart) : 0.f},
                .depth = {view->projection[2][2], view->projection[2][3]},
                .strength = drawShadow ? fullStrength : 0.f,
                .ambientShare = 1.f - strength,
                .ambientIntensity = fhConfigRtAmbientIntensity(),
                .hasSky = sky ? 1u : 0u,
                .showMask = showShadow       ? ShowShadow
                            : showAmbient    ? ShowAmbient
                            : showReflection ? ShowReflection
                            : drawLight && debug == DebugLights ? ShowLights
                                             : 0u,
                .hasReflection = drawReflection ? 1u : 0u,
                .hasLights = !drawLight ? 0u : drawLava ? 2u : 1u};
  Payload payload{.id = ++sFrameId,
                  .params = gfx::push_uniform(reinterpret_cast<const uint8_t*>(&params), sizeof(params)),
                  .lightImage = drawLight ? outputs[static_cast<size_t>(vk::Mask::Light)] : 0u};
  if (payload.params.size == 0) {
    return;
  }
  {
    std::lock_guard lock{sMutex};
    sFrames.push_back({payload.id, targets.depth, sky ? sky : targets.depth, targets.color});
    while (sFrames.size() > RetainedFrames) {
      sFrames.pop_front();
    }
  }
  if (gfx::push_custom_draw(sDrawType, &payload, sizeof(payload))) {
    fhRtSetLightsDrawn(lights > 0);
    if (drawShadow) {
      fhRtSetSunShadowScale(1.f - fhRtSunPresence());
    }
  }
}
