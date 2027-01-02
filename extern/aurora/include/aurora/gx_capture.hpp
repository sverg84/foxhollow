#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

#include <webgpu/webgpu_cpp.h>

namespace aurora::gx {

struct CapturedVertex {
  float position[3];
  float normal[3];
  float uv[2];
  float layerUv[2];
  uint32_t matrix;
  uint32_t color;
};

struct CapturedLight {
  float position[3];
  float direction[3];
  float color[3];
  float angle[3];
  float distance[3];

  bool operator==(const CapturedLight&) const = default;
};

struct CapturedLighting {
  bool diffuse = false;
  float material[3]{1.f, 1.f, 1.f};
  float ambient[3]{1.f, 1.f, 1.f};
  uint32_t lightCount = 0;
  CapturedLight lights[8];

  bool operator==(const CapturedLighting& other) const {
    return diffuse == other.diffuse && lightCount == other.lightCount &&
           std::ranges::equal(material, other.material) && std::ranges::equal(ambient, other.ambient) &&
           std::equal(lights, lights + lightCount, other.lights);
  }
};

struct CapturedShine {
  const void* texture = nullptr;
  uint32_t textureWidth = 0;
  uint32_t textureHeight = 0;
  uint32_t textureFormat = 0;
  uint8_t wrapS = 0;
  uint8_t wrapT = 0;
  float material[3]{};
  uint32_t lightCount = 0;
  CapturedLight lights[8]{};
  float diffuse[8]{};
};

struct CapturedShading {
  bool vertexColors = false;
  CapturedLighting vertex;
  const CapturedLighting* texture = nullptr;
  float textureScale[3]{};
  const CapturedShine* shine = nullptr;
  uint32_t shineChannel = 0;
  float shineAlpha = 0.f;
  bool shineTinted = false;

  bool operator==(const CapturedShading&) const = default;
};

enum class LayerBlend : uint8_t { None, Over, Add, Multiply };

struct CapturedLayer {
  LayerBlend blend = LayerBlend::None;
  bool lit = false;
  const void* texture = nullptr;
  uint32_t textureWidth = 0;
  uint32_t textureHeight = 0;
  uint32_t textureFormat = 0;
  uint8_t wrapS = 0;
  uint8_t wrapT = 0;
  uint8_t swap[3]{0, 1, 2};
  float uvMatrix[2][3]{{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}};
};

using CapturedMatrix = float[3][4];

struct CapturedDraw {
  std::chrono::steady_clock::time_point started;
  std::span<const CapturedVertex> vertices;
  std::span<const uint32_t> indices;
  const CapturedMatrix* matrices = nullptr;
  const CapturedMatrix* normalMatrices = nullptr;
  bool multipleMatrices = false;
  const void* positionArray = nullptr;
  float projection[4][4]{};
  bool offscreen = false;
  bool depthWrite = false;
  bool colorWrite = false;
  bool blend = false;
  bool additive = false;
  bool depthTest = false;
  bool alphaTest = false;
  uint8_t alphaReference = 0;
  const void* texture = nullptr;
  uint32_t textureWidth = 0;
  uint32_t textureHeight = 0;
  uint32_t textureFormat = 0;
  uint8_t wrapS = 0;
  uint8_t wrapT = 0;
  uint8_t swap[3]{0, 1, 2};
  float uvMatrix[2][3]{{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}};
  CapturedLayer layer;
  const CapturedShading* shading = nullptr;
  bool showFront = true;
  bool showBack = true;
  bool fog = false;
  float opacity = 1.f;
  float scale[4]{1.f, 1.f, 1.f, 1.f};
  float tint[4]{};
  float fade = 0.f;
  float fadeMatrix[2][3]{{1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}};
};

using DrawCapture = void (*)(const CapturedDraw& draw, void* userdata);

void set_draw_capture(DrawCapture capture, void* userdata, bool keepDraws = true, bool shading = false,
                      bool normals = false, bool mergeDraws = false);
void set_audit_view(uint8_t view);
void store_light_texture(const void* texture);
void store_shine_texture(const void* texture);
wgpu::Texture screen_texture(const void* key, uint32_t width, uint32_t height);
std::span<const uint8_t> texture_bytes(const void* data, uint32_t width, uint32_t height, uint32_t format);
std::vector<uint8_t> decode_texture(const void* data, uint32_t width, uint32_t height, uint32_t format);

} // namespace aurora::gx
