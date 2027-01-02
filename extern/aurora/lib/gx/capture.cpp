#include "capture.hpp"

#include "../gfx/recording.hpp"
#include "../gfx/texture.hpp"
#include "../gfx/texture_convert.hpp"
#include "aurora/dl.hpp"
#include "aurora/gx_capture.hpp"
#include "fifo.hpp"
#include "gx.hpp"
#include "shader_info.hpp"
#include "texture.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <span>
#include <vector>

#include <absl/container/flat_hash_map.h>

namespace aurora::gx {
namespace {
DrawCapture g_capture = nullptr;
void* g_captureUserdata = nullptr;
bool g_captureKeepDraws = true;
bool g_captureShading = false;
bool g_captureNormals = false;
bool g_captureMerges = false;
u8 g_auditView = 0;
std::vector<CapturedVertex> g_vertices;
std::vector<uint32_t> g_indices;
absl::flat_hash_map<const void*, CapturedLighting> g_lightTextures;
absl::flat_hash_map<const void*, CapturedShine> g_shineTextures;

struct PendingDraw {
  GXPrimitive primitive;
  GXVtxFmt format;
  u16 vertexCount;
  u32 stride;
  const u8* vertices;
  const u8* indices;
  u32 indexCount;
};
std::vector<PendingDraw> g_pending;

struct Attribute {
  GXAttrType type = GX_NONE;
  u32 offset = 0;
  u32 components = 0;
  u32 componentSize = 0;
  GXCompType componentType = GX_U8;
  float scale = 1.f;
  const AttrArray* array = nullptr;
};

u32 attribute_size(GXAttr attr, const VtxAttrFmt& fmt) noexcept {
  switch (g_gxState.vtxDesc[attr]) {
  case GX_DIRECT:
    return comp_type_size(attr, fmt.type) * comp_cnt_count(attr, fmt.cnt);
  case GX_INDEX8:
    return attr == GX_VA_NRM && fmt.cnt == GX_NRM_NBT3 ? 3 : 1;
  case GX_INDEX16:
    return attr == GX_VA_NRM && fmt.cnt == GX_NRM_NBT3 ? 6 : 2;
  default:
    return 0;
  }
}

Attribute find_attribute(GXAttr attr, GXVtxFmt fmt) noexcept {
  const auto& formats = g_gxState.vtxFmts[fmt].attrs;
  Attribute out;
  for (int i = GX_VA_PNMTXIDX; i < attr; ++i) {
    out.offset += attribute_size(static_cast<GXAttr>(i), formats[i]);
  }
  const auto& format = formats[attr];
  out.type = g_gxState.vtxDesc[attr];
  if (out.type == GX_NONE || attr < GX_VA_POS) {
    return out;
  }
  out.components = comp_cnt_count(attr, format.cnt);
  out.componentSize = comp_type_size(attr, format.type);
  out.componentType = format.type;
  out.scale = format.type == GX_F32 ? 1.f : std::ldexp(1.f, -static_cast<int>(format.frac));
  if (out.type != GX_DIRECT) {
    out.array = &g_gxState.arrays[attr];
  }
  return out;
}

template <typename T>
T load(const u8* data, bool littleEndian) noexcept {
  T value;
  std::memcpy(&value, data, sizeof(value));
  if constexpr (sizeof(T) != 1) {
    if (littleEndian != (std::endian::native == std::endian::little)) {
      return bswap(value);
    }
  }
  return value;
}

template <typename T, size_t N>
bool read_values(const Attribute& attribute, const u8* vertices, u32 stride, std::span<CapturedVertex> out,
                 float (CapturedVertex::*field)[N]) noexcept {
  const u32 count = std::min(static_cast<u32>(N), attribute.components);
  const size_t size = static_cast<size_t>(attribute.components) * attribute.componentSize;
  const auto* array = attribute.array;
  const bool littleEndian = array != nullptr && array->le;
  const float scale = attribute.scale;
  bool complete = true;
  vertices += attribute.offset;
  for (auto& vertex : out) {
    const u8* data = vertices;
    vertices += stride;
    if (array != nullptr) {
      const size_t offset =
          static_cast<size_t>(attribute.type == GX_INDEX8 ? *data : load<u16>(data, false)) * array->stride;
      if (array->data == nullptr || offset + size > array->size) {
        complete = false;
        continue;
      }
      data = static_cast<const u8*>(array->data) + offset;
    }
    for (u32 i = 0; i < count; ++i) {
      (vertex.*field)[i] = static_cast<float>(load<T>(data + i * sizeof(T), littleEndian)) * scale;
    }
  }
  return complete;
}

template <size_t N>
bool read_attribute(const Attribute& attribute, const u8* vertices, u32 stride, std::span<CapturedVertex> out,
                    float (CapturedVertex::*field)[N]) noexcept {
  switch (attribute.componentType) {
  case GX_U8:
    return read_values<u8>(attribute, vertices, stride, out, field);
  case GX_S8:
    return read_values<s8>(attribute, vertices, stride, out, field);
  case GX_U16:
    return read_values<u16>(attribute, vertices, stride, out, field);
  case GX_S16:
    return read_values<s16>(attribute, vertices, stride, out, field);
  case GX_F32:
    return read_values<f32>(attribute, vertices, stride, out, field);
  default:
    return false;
  }
}

u32 pack_color(u32 r, u32 g, u32 b, u32 a) noexcept { return r | g << 8 | b << 16 | a << 24; }

u32 read_color(const Attribute& attribute, const u8* vertex) noexcept {
  constexpr u32 White = UINT32_MAX;
  const u8* data = vertex + attribute.offset;
  bool littleEndian = false;
  const size_t size = static_cast<size_t>(attribute.components) * attribute.componentSize;
  if (attribute.array != nullptr) {
    const u32 index = attribute.type == GX_INDEX8 ? *data : load<u16>(data, false);
    const size_t offset = static_cast<size_t>(index) * attribute.array->stride;
    if (attribute.array->data == nullptr || offset + size > attribute.array->size) {
      return White;
    }
    data = static_cast<const u8*>(attribute.array->data) + offset;
    littleEndian = attribute.array->le;
  }
  switch (static_cast<u32>(attribute.componentType)) {
  case GX_RGBA4: {
    const u32 value = load<u16>(data, littleEndian);
    return pack_color((value >> 12) * 17, (value >> 8 & 15) * 17, (value >> 4 & 15) * 17, (value & 15) * 17);
  }
  case GX_RGB565: {
    const u32 value = load<u16>(data, littleEndian);
    return pack_color((value >> 11) * 255 / 31, (value >> 5 & 63) * 255 / 63, (value & 31) * 255 / 31, 255);
  }
  case GX_RGB8:
  case GX_RGBX8:
    return pack_color(data[0], data[1], data[2], 255);
  case GX_RGBA8:
    return pack_color(data[0], data[1], data[2], data[3]);
  default:
    return White;
  }
}

bool scales(const TevStage& stage, GXTevColorArg factor) noexcept {
  const auto& pass = stage.colorPass;
  const auto carries = [](GXTevColorArg arg) { return arg == GX_CC_TEXC || arg == GX_CC_CPREV; };
  return pass.a == GX_CC_ZERO && pass.d == GX_CC_ZERO &&
         ((carries(pass.b) && pass.c == factor) || (pass.b == factor && carries(pass.c)));
}

void read_channel(CapturedLighting& out, u32 channel) noexcept {
  const auto& config = g_gxState.colorChannelConfig[channel];
  const auto& state = g_gxState.colorChannelState[channel];
  for (u32 axis = 0; axis < 3; ++axis) {
    out.material[axis] = config.matSrc == GX_SRC_VTX ? 1.f : state.matColor[axis];
    out.ambient[axis] = config.lightingEnabled && config.ambSrc == GX_SRC_REG ? state.ambColor[axis] : 1.f;
  }
  if (!config.lightingEnabled || config.attnFn == GX_AF_SPEC) {
    return;
  }
  out.diffuse = config.diffFn != GX_DF_NONE;
  for (u32 i = 0; i < GX::MaxLights; ++i) {
    if (!state.lightMask.test(i)) {
      continue;
    }
    const auto& light = g_gxState.lights[i];
    auto& target = out.lights[out.lightCount++];
    for (u32 axis = 0; axis < 3; ++axis) {
      target.position[axis] = light.pos[axis];
      target.direction[axis] = light.dir[axis];
      target.color[axis] = light.color[axis];
      target.angle[axis] = config.attnFn == GX_AF_NONE ? (axis == 0 ? 1.f : 0.f) : light.cosAtt[axis];
      target.distance[axis] = config.attnFn == GX_AF_NONE ? (axis == 0 ? 1.f : 0.f) : light.distAtt[axis];
    }
  }
}

CapturedShine read_shine() noexcept {
  CapturedShine out;
  const auto& texture = g_gxState.loadedTextures[g_gxState.tevStages[0].texMapId % MaxTextures];
  out.texture = texture.data;
  out.textureWidth = texture.width();
  out.textureHeight = texture.height();
  out.textureFormat = texture.format();
  out.wrapS = static_cast<uint8_t>(texture.wrap_s());
  out.wrapT = static_cast<uint8_t>(texture.wrap_t());
  for (u32 axis = 0; axis < 3; ++axis) {
    out.material[axis] = g_gxState.colorChannelState[GX_COLOR0].matColor[axis];
  }
  for (const u32 channel : {GX_COLOR0, GX_COLOR1}) {
    const auto& glossy = g_gxState.colorChannelState[channel].lightMask;
    const auto& facing = g_gxState.colorChannelState[channel + GX_ALPHA0].lightMask;
    float diffuse = 0.f;
    for (u32 i = 0; i < GX::MaxLights; ++i) {
      const auto& light = g_gxState.lights[i];
      diffuse += facing.test(i) && light.distAtt[0] > 0.f ? light.color[3] * light.cosAtt[0] / light.distAtt[0] : 0.f;
    }
    for (u32 i = 0; i < GX::MaxLights && out.lightCount < std::size(out.lights); ++i) {
      if (!glossy.test(i)) {
        continue;
      }
      const auto& light = g_gxState.lights[i];
      out.diffuse[out.lightCount] = diffuse;
      auto& target = out.lights[out.lightCount++];
      for (u32 axis = 0; axis < 3; ++axis) {
        target.position[axis] = light.pos[axis];
        target.direction[axis] = light.dir[axis];
        target.color[axis] = light.color[axis];
        target.angle[axis] = light.cosAtt[axis];
        target.distance[axis] = light.distAtt[axis];
      }
    }
  }
  return out;
}

void find_shine(CapturedShading& out, const TevStage& stage) noexcept {
  const auto& pass = stage.colorPass;
  if (stage.colorOp.outReg != GX_TEVREG2 || pass.a != GX_CC_ZERO) {
    return;
  }
  if (out.shine != nullptr) {
    out.shineTinted |= pass.b == GX_CC_C2 && pass.c == GX_CC_TEXC;
  } else if (pass.b == GX_CC_TEXC && stage.texMapId < MaxTextures) {
    const auto it = g_shineTextures.find(g_gxState.loadedTextures[stage.texMapId].data);
    if (it != g_shineTextures.end()) {
      out.shine = &it->second;
      out.shineChannel = g_gxState.tevSwapTable[stage.tevSwapTex].red;
      out.shineAlpha = g_gxState.colorRegs[GX_TEVREG2][3];
    }
  }
}

const CapturedLighting* find_light_texture(const TevStage& stage) noexcept {
  const auto& pass = stage.colorPass;
  if (pass.a != GX_CC_ZERO || pass.b != GX_CC_TEXC || pass.c != GX_CC_KONST || stage.texMapId >= MaxTextures) {
    return nullptr;
  }
  const auto it = g_lightTextures.find(g_gxState.loadedTextures[stage.texMapId].data);
  return it != g_lightTextures.end() ? &it->second : nullptr;
}

void find_shading(CapturedShading& out) noexcept {
  std::array<float, 3> factor{1.f, 1.f, 1.f};
  u32 channel = UINT32_MAX;
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    const auto& stage = g_gxState.tevStages[i];
    const auto& pass = stage.colorPass;
    if (channel == UINT32_MAX && (pass.a == GX_CC_RASC || pass.b == GX_CC_RASC || pass.c == GX_CC_RASC ||
                                  pass.d == GX_CC_RASC)) {
      if (stage.channelId == GX_COLOR0 || stage.channelId == GX_COLOR0A0) {
        channel = 0;
      } else if (stage.channelId == GX_COLOR1 || stage.channelId == GX_COLOR1A1) {
        channel = 1;
      }
    }
    find_shine(out, stage);
    const auto* found = out.texture == nullptr ? find_light_texture(stage) : nullptr;
    if (found != nullptr || scales(stage, GX_CC_KONST)) {
      const auto konst = resolve_konst(g_gxState.tevKColorSels[i], g_gxState.tevKAlphaSels[i]);
      for (u32 axis = 0; axis < 3; ++axis) {
        if (found != nullptr) {
          out.textureScale[axis] = konst[axis];
        } else {
          factor[axis] *= konst[axis];
        }
      }
    }
    if (found != nullptr) {
      out.texture = found;
    }
  }
  if (channel < g_gxState.numChans) {
    read_channel(out.vertex, channel);
    out.vertexColors = channel == 0 && g_gxState.colorChannelConfig[channel].matSrc == GX_SRC_VTX;
  } else if (out.texture != nullptr) {
    std::fill_n(out.vertex.material, 3, 0.f);
  }
  for (u32 axis = 0; axis < 3; ++axis) {
    out.vertex.material[axis] *= factor[axis];
    out.textureScale[axis] *= factor[axis];
  }
}

void find_tint(CapturedDraw& draw, const TevStage& stage, const auto& konst) noexcept {
  const auto& color = stage.colorPass;
  if (color.a == GX_CC_CPREV && color.b == GX_CC_KONST && color.c == GX_CC_A0 && color.d == GX_CC_ZERO) {
    for (size_t channel = 0; channel < 3; ++channel) {
      draw.tint[channel] = konst[channel];
    }
    draw.tint[3] = g_gxState.colorRegs[GX_TEVREG0][3];
  }
}

void find_tints(CapturedDraw& draw) noexcept {
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    find_tint(draw, g_gxState.tevStages[i], resolve_konst(g_gxState.tevKColorSels[i], g_gxState.tevKAlphaSels[i]));
  }
}

void find_fade(CapturedDraw& draw) noexcept {
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    const auto& stage = g_gxState.tevStages[i];
    const auto& alpha = stage.alphaPass;
    const auto konst = resolve_konst(g_gxState.tevKColorSels[i], g_gxState.tevKAlphaSels[i]);
    if (alpha.a == GX_CA_ZERO && (alpha.b == GX_CA_APREV || alpha.b == GX_CA_TEXA) && alpha.c == GX_CA_KONST &&
        alpha.d == GX_CA_ZERO) {
      draw.opacity *= konst[3];
    }
    find_tint(draw, stage, konst);
    if (alpha.a == GX_CA_ZERO && alpha.b == GX_CA_KONST && alpha.c == GX_CA_TEXA && alpha.d == GX_CA_ZERO &&
        stage.alphaOp.outReg == GX_TEVREG0 && stage.texCoordId < MaxTexCoord) {
      const auto& generator = g_gxState.tcgs[stage.texCoordId];
      draw.fade = konst[3] * (stage.alphaOp.scale == GX_CS_SCALE_4 ? 4.f : 1.f);
      if (generator.mtx >= GX_TEXMTX0 && generator.mtx <= GX_TEXMTX9) {
        const auto& matrix = g_gxState.texMtxs[(generator.mtx - GX_TEXMTX0) / 3];
        for (size_t axis = 0; axis < 2; ++axis) {
          draw.fadeMatrix[0][axis] = matrix.m0[axis];
          draw.fadeMatrix[1][axis] = matrix.m1[axis];
        }
        draw.fadeMatrix[0][2] = matrix.m0[2] + matrix.m0[3];
        draw.fadeMatrix[1][2] = matrix.m1[2] + matrix.m1[3];
      }
    }
  }
}

void find_scale(CapturedDraw& draw) noexcept {
  const auto& factor = g_gxState.colorRegs[GX_TEVREG1];
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    const auto& color = g_gxState.tevStages[i].colorPass;
    const auto& alpha = g_gxState.tevStages[i].alphaPass;
    if (color.a == GX_CC_ZERO && color.d == GX_CC_ZERO && (color.b == GX_CC_C1 || color.c == GX_CC_C1)) {
      for (size_t channel = 0; channel < 3; ++channel) {
        draw.scale[channel] *= factor[channel];
      }
    }
    if (alpha.a == GX_CA_ZERO && alpha.d == GX_CA_ZERO && (alpha.b == GX_CA_A1 || alpha.c == GX_CA_A1)) {
      draw.scale[3] *= factor[3];
    }
  }
}

bool samples_vertex_uvs(const TevStage& stage) noexcept {
  if (stage.texMapId >= MaxTextures || stage.texCoordId >= MaxTexCoord) {
    return false;
  }
  const auto source = g_gxState.tcgs[stage.texCoordId].src;
  return source >= GX_TG_TEX0 && source <= GX_TG_TEX7;
}

template <typename T>
GXAttr read_texture(T& out, const TevStage& stage) noexcept {
  const auto& generator = g_gxState.tcgs[stage.texCoordId];
  const auto& texture = g_gxState.loadedTextures[stage.texMapId];
  out.texture = texture.data;
  out.textureWidth = texture.width();
  out.textureHeight = texture.height();
  out.textureFormat = texture.format();
  out.wrapS = static_cast<uint8_t>(texture.wrap_s());
  out.wrapT = static_cast<uint8_t>(texture.wrap_t());
  const auto& swap = g_gxState.tevSwapTable[stage.tevSwapTex];
  out.swap[0] = static_cast<uint8_t>(swap.red);
  out.swap[1] = static_cast<uint8_t>(swap.green);
  out.swap[2] = static_cast<uint8_t>(swap.blue);
  if (generator.type == GX_TG_MTX2x4 && generator.mtx >= GX_TEXMTX0 && generator.mtx <= GX_TEXMTX9) {
    const auto& matrix = g_gxState.texMtxs[(generator.mtx - GX_TEXMTX0) / 3];
    const Vec4<float>* rows[2] = {&matrix.m0, &matrix.m1};
    for (u32 row = 0; row < 2; ++row) {
      out.uvMatrix[row][0] = (*rows[row])[0];
      out.uvMatrix[row][1] = (*rows[row])[1];
      out.uvMatrix[row][2] = (*rows[row])[2] + (*rows[row])[3];
    }
  }
  if (generator.type == GX_TG_MTX2x4 && generator.postMtx != GX_PTIDENTITY) {
    const auto& matrix = g_gxState.ptTexMtxs[(generator.postMtx - GX_PTTEXMTX0) / 3];
    const Vec4<float>* rows[2] = {&matrix.m0, &matrix.m1};
    float moved[2][3];
    for (u32 row = 0; row < 2; ++row) {
      for (u32 column = 0; column < 3; ++column) {
        moved[row][column] = (*rows[row])[0] * out.uvMatrix[0][column] + (*rows[row])[1] * out.uvMatrix[1][column];
      }
      moved[row][2] += (*rows[row])[2] + (*rows[row])[3];
    }
    std::memcpy(out.uvMatrix, moved, sizeof(moved));
  }
  return static_cast<GXAttr>(GX_VA_TEX0 + (generator.src - GX_TG_TEX0));
}

GXAttr find_base_texture(CapturedDraw& draw) noexcept {
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    if (samples_vertex_uvs(g_gxState.tevStages[i])) {
      return read_texture(draw, g_gxState.tevStages[i]);
    }
  }
  return GX_VA_NULL;
}

LayerBlend layer_blend(const TevStage& stage) noexcept {
  const auto& pass = stage.colorPass;
  if (stage.colorOp.outReg != GX_TEVPREV) {
    return LayerBlend::None;
  }
  if (pass.a == GX_CC_TEXC && pass.b == GX_CC_CPREV && pass.c == GX_CC_APREV && pass.d == GX_CC_ZERO) {
    return LayerBlend::Over;
  }
  if (pass.a == GX_CC_TEXC && pass.b == GX_CC_ZERO && pass.c == GX_CC_ZERO && pass.d == GX_CC_CPREV) {
    return LayerBlend::Add;
  }
  if (pass.a == GX_CC_ZERO && pass.b == GX_CC_TEXC && pass.c == GX_CC_CPREV && pass.d == GX_CC_ZERO) {
    return LayerBlend::Multiply;
  }
  return LayerBlend::None;
}

GXAttr find_layer(CapturedLayer& out) noexcept {
  u32 base = MaxTextures;
  GXAttr attribute = GX_VA_NULL;
  for (u32 i = 0; i < g_gxState.numTevStages; ++i) {
    const auto& stage = g_gxState.tevStages[i];
    if (attribute != GX_VA_NULL) {
      out.lit |= scales(stage, GX_CC_C1) || scales(stage, GX_CC_RASC) ||
                 (stage.colorPass.a == GX_CC_ZERO && stage.colorPass.b == GX_CC_CPREV && stage.colorPass.c == GX_CC_C1);
    } else if (samples_vertex_uvs(stage)) {
      if (base == MaxTextures) {
        base = stage.texMapId;
      } else if (stage.texMapId != base && layer_blend(stage) != LayerBlend::None) {
        out.blend = layer_blend(stage);
        attribute = read_texture(out, stage);
      }
    }
  }
  return attribute;
}
} // namespace

void set_draw_capture(DrawCapture capture, void* userdata, bool keepDraws, bool shading, bool normals,
                      bool mergeDraws) {
  fifo::drain();
  g_capture = capture;
  g_captureUserdata = userdata;
  g_captureKeepDraws = capture == nullptr || keepDraws;
  g_captureShading = shading;
  g_captureNormals = shading || normals;
  g_captureMerges = mergeDraws;
}

void set_audit_view(uint8_t view) {
  if (g_auditView != view) {
    fifo::drain();
    g_auditView = view;
    g_gxState.dirty |= DirtyPipeline;
  }
}

void store_light_texture(const void* texture) {
  fifo::drain();
  auto& lighting = g_lightTextures[texture];
  lighting = {};
  read_channel(lighting, 0);
}

void store_shine_texture(const void* texture) {
  fifo::drain();
  g_shineTextures[texture] = read_shine();
}

wgpu::Texture screen_texture(const void* key, uint32_t width, uint32_t height) {
  fifo::drain();
  const GXState::CopyTextureKey cacheKey{.dest = key, .width = width, .height = height, .format = GX_TF_RGBA8};
  auto it = g_gxState.copyTextureCache.find(cacheKey);
  if (it == g_gxState.copyTextureCache.end()) {
    evict_copy_texture(key);
    it = g_gxState.copyTextureCache
             .emplace(cacheKey, GXState::CopyTextureRef{.handle = gfx::new_dynamic_texture_2d(width, height, 1, GX_TF_RGBA8,
                                                                                               "Screen Texture")})
             .first;
  }
  auto& bound = g_gxState.copyTextures[key];
  if (bound.handle != it->second.handle) {
    bound = it->second;
    texture::invalidate_bindings();
  }
  return it->second.handle->texture;
}

std::span<const uint8_t> texture_bytes(const void* data, uint32_t width, uint32_t height, uint32_t format) {
  switch (format) {
  case GX_TF_I4:
  case GX_TF_I8:
  case GX_TF_IA4:
  case GX_TF_IA8:
  case GX_TF_RGB565:
  case GX_TF_RGB5A3:
  case GX_TF_RGBA8:
  case GX_TF_CMPR:
    break;
  default:
    return {};
  }
  if (data == nullptr || width == 0 || height == 0 || width > 1024 || height > 1024) {
    return {};
  }
  return {static_cast<const uint8_t*>(data),
          GXGetTexBufferSize(static_cast<u16>(width), static_cast<u16>(height), format, GX_FALSE, 0)};
}

std::vector<uint8_t> decode_texture(const void* data, uint32_t width, uint32_t height, uint32_t format) {
  const auto bytes = texture_bytes(data, width, height, format);
  if (bytes.empty()) {
    return {};
  }
  const auto converted = gfx::convert_texture(format, width, height, 1, {bytes.data(), bytes.size()});
  if (converted.data.size() < static_cast<size_t>(width) * height * 4) {
    return {};
  }
  return {converted.data.data(), converted.data.data() + static_cast<size_t>(width) * height * 4};
}

namespace capture {
bool active() noexcept { return g_capture != nullptr; }
u8 audit_view() noexcept { return g_auditView; }
bool keep_draws() noexcept { return g_captureKeepDraws; }

void submit(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, u32 stride, const u8* vertices, const u8* indices,
            u32 indexCount) noexcept {
  if (!g_pending.empty() && g_pending.back().format != fmt) {
    flush();
  }
  g_pending.push_back({prim, fmt, vtxCount, stride, vertices, indices, indexCount});
}

void flush() noexcept {
  if (g_pending.empty()) {
    return;
  }
  const auto fmt = g_pending.front().format;
  const auto started = std::chrono::steady_clock::now();
  const auto position = find_attribute(GX_VA_POS, fmt);
  if (position.type == GX_NONE) {
    g_pending.clear();
    return;
  }

  CapturedDraw draw;
  draw.started = started;
  const auto matrixIndex = find_attribute(GX_VA_PNMTXIDX, fmt);
  const GXAttr uvAttr = find_base_texture(draw);
  const auto uv = uvAttr != GX_VA_NULL ? find_attribute(uvAttr, fmt) : Attribute{};
  Attribute layerUv;
  CapturedShading shading;
  Attribute color;
  Attribute normal;
  if (g_captureNormals) {
    normal = find_attribute(GX_VA_NRM, fmt);
  }
  if (g_captureShading) {
    find_shading(shading);
    if (const GXAttr layerAttr = find_layer(draw.layer); layerAttr != GX_VA_NULL) {
      layerUv = find_attribute(layerAttr, fmt);
    }
    draw.shading = &shading;
    if (!g_gxState.depthUpdate) {
      find_fade(draw);
      find_scale(draw);
    } else {
      find_tints(draw);
    }
    if (shading.vertexColors) {
      color = find_attribute(GX_VA_CLR0, fmt);
    }
  }
  CapturedMatrix matrices[MaxPnMtx];
  CapturedMatrix normalMatrices[MaxPnMtx];
  for (u32 i = 0; i < MaxPnMtx; ++i) {
    std::memcpy(matrices[i], &g_gxState.pnMtx[i].pos, sizeof(matrices[i]));
    std::memcpy(normalMatrices[i], &g_gxState.pnMtx[i].nrm, sizeof(normalMatrices[i]));
  }

  draw.matrices = matrices;
  draw.normalMatrices = normalMatrices;
  draw.positionArray = position.array != nullptr ? position.array->data : nullptr;
  std::memcpy(draw.projection, &g_gxState.proj, sizeof(draw.projection));
  draw.offscreen = gfx::in_offscreen();
  draw.depthWrite = g_gxState.depthCompare && g_gxState.depthUpdate;
  draw.colorWrite = g_gxState.colorUpdate;
  draw.blend = g_gxState.blendMode != GX_BM_NONE;
  draw.additive = draw.blend && g_gxState.blendFacDst == GX_BL_ONE;
  draw.depthTest = g_gxState.depthCompare;
  draw.fog = g_gxState.fog.type != GX_FOG_NONE;
  draw.showFront = g_gxState.cullMode != GX_CULL_FRONT && g_gxState.cullMode != GX_CULL_ALL;
  draw.showBack = g_gxState.cullMode != GX_CULL_BACK && g_gxState.cullMode != GX_CULL_ALL;
  draw.alphaTest = static_cast<bool>(g_gxState.alphaCompare);
  draw.alphaReference = static_cast<uint8_t>(g_gxState.alphaCompare.ref0);

  g_vertices.clear();
  g_indices.clear();
  const auto deliver = [&](size_t vertexCount) {
    draw.vertices = std::span{g_vertices}.first(vertexCount);
    draw.indices = g_indices;
    g_capture(draw, g_captureUserdata);
    draw.started = std::chrono::steady_clock::now();
    g_vertices.erase(g_vertices.begin(), g_vertices.begin() + static_cast<ptrdiff_t>(vertexCount));
    g_indices.clear();
  };
  for (const auto& pending : g_pending) {
    auto firstVertex = static_cast<u32>(g_vertices.size());
    g_vertices.resize(firstVertex + pending.vertexCount,
                      CapturedVertex{.matrix = g_gxState.currentPnMtx, .color = UINT32_MAX});
    auto added = std::span{g_vertices}.subspan(firstVertex);
    bool multipleMatrices = false;
    if (matrixIndex.type == GX_DIRECT) {
      const u8* data = pending.vertices + matrixIndex.offset;
      for (auto& vertex : added) {
        vertex.matrix = std::min<u32>(*data / 3, MaxPnMtx - 1);
        multipleMatrices |= vertex.matrix != added.front().matrix;
        data += pending.stride;
      }
    }
    if (!read_attribute(position, pending.vertices, pending.stride, added, &CapturedVertex::position)) {
      g_vertices.resize(firstVertex);
      continue;
    }
    if (normal.type != GX_NONE) {
      read_attribute(normal, pending.vertices, pending.stride, added, &CapturedVertex::normal);
    }
    if (uv.type != GX_NONE) {
      read_attribute(uv, pending.vertices, pending.stride, added, &CapturedVertex::uv);
    }
    if (layerUv.type != GX_NONE) {
      read_attribute(layerUv, pending.vertices, pending.stride, added, &CapturedVertex::layerUv);
    }
    if (color.type != GX_NONE) {
      const u8* data = pending.vertices;
      for (auto& vertex : added) {
        vertex.color = read_color(color, data);
        data += pending.stride;
      }
    }

    if (firstVertex != 0 && (draw.multipleMatrices != multipleMatrices ||
                             (!multipleMatrices && g_vertices.front().matrix != added.front().matrix))) {
      deliver(firstVertex);
      firstVertex = 0;
    }
    draw.multipleMatrices = multipleMatrices;
    const size_t firstIndex = g_indices.size();
    if (pending.indices != nullptr) {
      g_indices.resize(firstIndex + pending.indexCount);
      for (u32 i = 0; i < pending.indexCount; ++i) {
        u16 index;
        std::memcpy(&index, pending.indices + i * sizeof(index), sizeof(index));
        g_indices[firstIndex + i] = firstVertex + index;
      }
    } else if (!dl::expand_triangles(pending.primitive, pending.vertexCount, [&](u16 a, u16 b, u16 c) {
                 g_indices.insert(g_indices.end(), {firstVertex + a, firstVertex + b, firstVertex + c});
               })) {
      g_vertices.resize(firstVertex);
      continue;
    }
    if (!g_captureMerges) {
      deliver(g_vertices.size());
    } else if (g_indices.size() == firstIndex) {
      g_vertices.resize(firstVertex);
    }
  }
  if (!g_vertices.empty()) {
    deliver(g_vertices.size());
  }
  g_pending.clear();
}
} // namespace capture
} // namespace aurora::gx
