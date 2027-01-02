#include "foxhollow_audit.hpp"
#include "foxhollow_vk_scene.hpp"
#include "foxhollow_vk.h"
#include "foxhollow_vk_timing.hpp"

#include <aurora/gfx.hpp>
#include <aurora/gx_capture.hpp>
#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <unordered_set>
#include <utility>

namespace foxhollow::vk {
namespace {
using aurora::gx::CapturedDraw;
using aurora::gx::CapturedMatrix;

constexpr uint64_t DynamicFrames = 120;
constexpr uint64_t TextureCheckFrames = 16;
constexpr float ProjectionTolerance = 1e-3f;
constexpr uint32_t WorldSpace = UINT32_MAX;
constexpr uint32_t VisibleAlpha = 128;
constexpr uint32_t AlphaMask = 0xff000000u;
constexpr uint32_t HeatedShader = 0x80;
constexpr float LavaRed = 0.8f;
constexpr float LavaGreenLow = 0.45f;
constexpr float LavaGreenHigh = 0.7f;
constexpr float LavaBlue = 0.03f;
constexpr float LavaFlatness = 0.9f;
constexpr float LavaFill = 0.6f;
constexpr float LavaSlack = 2.f;
constexpr float LavaNear = 10000.f;
constexpr int LavaSplits = 3;

struct Matrix {
  float m[3][4]{};

  bool operator==(const Matrix&) const = default;
};

struct Bounds {
  std::array<float, 3> low{INFINITY, INFINITY, INFINITY};
  std::array<float, 3> high{-INFINITY, -INFINITY, -INFINITY};
};

struct BlockPart {
  std::shared_ptr<const Mesh> mesh;
  std::vector<Surface> surfaces;
  std::vector<FhVkSurface> sources;
  std::optional<Bounds> floor;
  std::vector<LavaPatch> lava;
};

using Block = std::array<BlockPart, FH_VK_PART_COUNT>;
constexpr std::array<uint32_t, FH_VK_PART_COUNT> PartMasks{MaskTerrain, MaskSheet, MaskWater};

struct Tracked {
  uint64_t hash = 0;
  uint64_t changed = 0;
  uint64_t seen = 0;
};

struct TrackedTexture {
  uint64_t hash = 0;
  uint64_t due = 0;
  uint64_t seen = 0;
};

struct ObjectDraw {
  uint32_t firstVertex = 0;
  uint32_t vertexCount = 0;
  uint32_t firstIndex = 0;
  uint32_t indexCount = 0;
  uint32_t matrix = 0;
  uint32_t surface = 0;
};

struct Object {
  const void* positionArray = nullptr;
  bool skinned = false;
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 2>> uvs;
  std::vector<std::array<float, 2>> layerUvs;
  std::vector<uint32_t> colors;
  std::vector<std::array<float, 3>> normals;
  std::vector<uint32_t> indices;
  std::vector<ObjectDraw> draws;
  std::vector<Matrix> matrices;
  std::vector<Surface> surfaces;
};

struct Effects {
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 2>> uvs;
  std::vector<uint32_t> colors;
  std::vector<Surface> surfaces;
  std::vector<std::vector<uint32_t>> indices;
};

struct SkyMesh {
  Matrix matrix;
  bool showFront = true;
  bool showBack = true;
  SkyLayer layer;
};

struct LastShade {
  aurora::gx::CapturedShading shading;
  Surface surface{};
};

struct Counts {
  uint64_t frames = 0;
  uint64_t draws = 0;
  uint64_t skipped = 0;
  uint64_t duplicates = 0;
  uint64_t unreadable = 0;
  uint64_t hidden = 0;
  double captureMs = 0.0;
  double hiddenMs = 0.0;
};

struct State {
  bool enabled = false;
  bool forced = false;
  bool wanted = false;
  bool capturing = false;
  bool shading = false;
  bool normals = false;
  bool enclosed = false;
  bool failed = false;
  uint64_t frame = 0;
  bool hidden = false;
  Stopwatch hiddenWatch;
  Stopwatch effectWatch;
  double captureMs = 0.0;
  double hiddenMs = 0.0;
  Matrix inverseView;
  float projection[2]{};
  std::array<float, 3> terrainColor{1.f, 1.f, 1.f};
  void (*animate)(const void*, FhVkSurface*) = nullptr;
  void (*light)(const FhVkSurface*, const float*, FhVkSurfaceLights*) = nullptr;
  Environment environment;
  std::vector<SkyMesh> sky;
  std::vector<Bounds> floors;
  std::vector<Bounds> lastFloors;
  std::shared_ptr<Scene> scene;
  Object object;
  Effects effects;
  std::unordered_map<const void*, Block> blocks;
  std::unordered_map<uint64_t, Tracked> tracked;
  std::unordered_map<TextureKey, TrackedTexture, TextureHash> textures;
  std::unordered_map<uint64_t, std::array<float, 3>> lavaColors;
  std::unordered_set<uint64_t> placed;
  std::unordered_map<uint64_t, uint32_t> lightings;
  std::optional<LastShade> lastShade;
  std::unordered_map<const void*, uint32_t> occurrences;
  std::vector<const void*> sources;
  std::unordered_set<const void*> characters;
  std::unordered_set<const void*> lamps;
  std::unordered_set<const void*> glows;
  std::unordered_set<const void*> hulls;
  std::unordered_set<const void*> rooms;
  std::unique_ptr<SceneBuilder> builder;
  std::unique_ptr<MaskPass> masks;
  std::unique_ptr<AuditPass> audit;
  Counts counts;
};

State& sScene = *new State;

Matrix multiply(const Matrix& a, const float (&b)[3][4]) {
  Matrix out;
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 4; ++column) {
      out.m[row][column] = a.m[row][0] * b[0][column] + a.m[row][1] * b[1][column] + a.m[row][2] * b[2][column] +
                           (column == 3 ? a.m[row][3] : 0.f);
    }
  }
  return out;
}

Matrix invert(const float* view) {
  const auto at = [view](int row, int column) { return static_cast<double>(view[row * 4 + column]); };
  double cofactors[3][3];
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 3; ++column) {
      const int r1 = (row + 1) % 3;
      const int r2 = (row + 2) % 3;
      const int c1 = (column + 1) % 3;
      const int c2 = (column + 2) % 3;
      cofactors[row][column] = at(r1, c1) * at(r2, c2) - at(r1, c2) * at(r2, c1);
    }
  }
  const double determinant = at(0, 0) * cofactors[0][0] + at(0, 1) * cofactors[0][1] + at(0, 2) * cofactors[0][2];
  Matrix out;
  if (determinant == 0.0) {
    return out;
  }
  for (int row = 0; row < 3; ++row) {
    double offset = 0.0;
    for (int column = 0; column < 3; ++column) {
      const double value = cofactors[column][row] / determinant;
      out.m[row][column] = static_cast<float>(value);
      offset -= value * at(column, 3);
    }
    out.m[row][3] = static_cast<float>(offset);
  }
  return out;
}

std::array<float, 3> transform(const Matrix& matrix, const std::array<float, 3>& p) {
  std::array<float, 3> out;
  for (int row = 0; row < 3; ++row) {
    out[row] = matrix.m[row][0] * p[0] + matrix.m[row][1] * p[1] + matrix.m[row][2] * p[2] + matrix.m[row][3];
  }
  return out;
}

std::array<float, 3> rotate(const Matrix& matrix, const std::array<float, 3>& p) {
  std::array<float, 3> out;
  for (int row = 0; row < 3; ++row) {
    out[row] = matrix.m[row][0] * p[0] + matrix.m[row][1] * p[1] + matrix.m[row][2] * p[2];
  }
  return out;
}

uint32_t pack_normal(const std::array<float, 3>& n) {
  const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  const float divisor = std::max(length, 1.f);
  uint32_t out = 0;
  for (int axis = 0; axis < 3 && length > 1e-10f; ++axis) {
    const double value = n[axis] / divisor * 511.f;
    out |= (static_cast<uint32_t>(static_cast<int32_t>(value + std::copysign(0.5, value))) & 1023u) << (axis * 10);
  }
  return out;
}

template <class T>
uint64_t hash_data(const std::vector<T>& data, uint64_t seed) {
  return XXH3_64bits_withSeed(data.data(), data.size() * sizeof(T), seed);
}

uint64_t hash_mesh(const Mesh& mesh) {
  uint64_t hash = hash_data(mesh.indices, hash_data(mesh.uvs, hash_data(mesh.positions, mesh.positions.size())));
  if (!mesh.colors.empty()) {
    hash = hash_data(mesh.colors, hash);
  }
  if (!mesh.layerUvs.empty()) {
    hash = hash_data(mesh.layerUvs, hash);
  }
  if (!mesh.normals.empty()) {
    hash = hash_data(mesh.normals, hash);
  }
  for (const auto& part : mesh.parts) {
    const std::array<uint32_t, 3> values{part.firstIndex, part.indexCount, part.opaque ? 1u : 0u};
    hash = XXH3_64bits_withSeed(values.data(), sizeof(values), hash);
  }
  return hash;
}

uint32_t wrap_index(uint32_t s, uint32_t t) {
  return std::min(s, WrapModes - 1) * WrapModes + std::min(t, WrapModes - 1);
}

uint32_t wrap_flags(uint32_t s, uint32_t t) { return wrap_index(s, t) << SurfaceWrapShift; }

TextureKey texture_key(const FhVkTexture& texture) {
  return {texture.data, texture.width, texture.height, texture.format};
}

void read_layers(Surface& surface, const FhVkSurface& in) {
  constexpr uint32_t WrapMask = (15u << SurfaceWrapShift) | (15u << SurfaceLayerWrapShift);
  const auto& base = in.layers[0];
  const auto& layer = in.layers[1];
  surface.texture = texture_key(base.texture);
  surface.uvMatrix = {1.f, 0.f, base.scroll[0], 0.f, 1.f, base.scroll[1]};
  surface.flags = (surface.flags & ~WrapMask) | wrap_flags(base.texture.wrapS, base.texture.wrapT) |
                  wrap_index(layer.texture.wrapS, layer.texture.wrapT) << SurfaceLayerWrapShift;
  surface.layerTexture = in.blend != 0 ? texture_key(layer.texture) : TextureKey{};
  surface.layerScroll = {layer.scroll[0], layer.scroll[1]};
}

void load_texture(const TextureKey& key) {
  const auto [it, inserted] = sScene.textures.try_emplace(key);
  auto& tracked = it->second;
  if (!inserted && tracked.seen == sScene.frame) {
    return;
  }
  tracked.seen = sScene.frame;
  if (tracked.due > sScene.frame) {
    return;
  }
  const auto bytes = aurora::gx::texture_bytes(key.data, key.width, key.height, key.format);
  const uint64_t hash = bytes.empty() ? 0 : XXH3_64bits(bytes.data(), bytes.size());
  tracked.due = sScene.frame + TextureCheckFrames + (inserted ? hash % TextureCheckFrames : 0);
  if (bytes.empty()) {
    ++sScene.counts.unreadable;
    return;
  }
  if (!inserted && tracked.hash == hash) {
    return;
  }
  tracked.hash = hash;
  auto pixels = aurora::gx::decode_texture(key.data, key.width, key.height, key.format);
  if (!pixels.empty()) {
    sScene.scene->textures.push_back({key, std::move(pixels)});
  }
}

void load_textures() {
  for (const auto& instance : sScene.scene->instances) {
    for (const auto& surface : instance.surfaces) {
      if ((sScene.shading || (surface.flags & SurfaceAlphaTest) != 0) && surface.texture.data != nullptr) {
        load_texture(surface.texture);
      }
      for (const auto& key : {surface.layerTexture, surface.shineTexture}) {
        if (sScene.shading && key.data != nullptr) {
          load_texture(key);
        }
      }
    }
  }
  if (sScene.shading) {
    const auto& environment = sScene.scene->environment;
    for (const auto& key :
         {environment.gradient, environment.clouds, environment.waves, environment.haze, environment.noise}) {
      if (key.data != nullptr) {
        load_texture(key);
      }
    }
    for (const auto& layer : environment.layers) {
      load_texture(layer.texture);
    }
  }
  std::erase_if(sScene.textures,
                [](const auto& entry) { return entry.second.seen + DynamicFrames < sScene.frame; });
}

std::array<float, 3> find_lava_color(const TextureKey& key) {
  const auto bytes = key.data == nullptr ? std::span<const uint8_t>{}
                                         : aurora::gx::texture_bytes(key.data, key.width, key.height, key.format);
  if (bytes.empty()) {
    return {};
  }
  const auto [it, inserted] = sScene.lavaColors.try_emplace(XXH3_64bits(bytes.data(), bytes.size()));
  if (inserted) {
    const auto pixels = aurora::gx::decode_texture(key.data, key.width, key.height, key.format);
    std::array<double, 3> sum{};
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
      for (size_t channel = 0; channel < 3; ++channel) {
        sum[channel] += pixels[i + channel];
      }
    }
    std::array<float, 3> mean{};
    for (size_t channel = 0; channel < 3 && !pixels.empty(); ++channel) {
      mean[channel] = static_cast<float>(sum[channel] * 4.0 / static_cast<double>(pixels.size()) / 255.0);
    }
    if (mean[0] > LavaRed && mean[1] > LavaGreenLow && mean[1] < LavaGreenHigh && mean[2] < LavaBlue) {
      it->second = {mean[0], mean[1] * mean[1] / mean[0], mean[2]};
    }
  }
  return it->second;
}

using Point = std::array<float, 3>;

Point subtract(const Point& a, const Point& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

Point cross(const Point& a, const Point& b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

float dot(const Point& a, const Point& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

Point scale(const Point& a, float by) { return {a[0] * by, a[1] * by, a[2] * by}; }

void split_lava(const std::vector<std::array<Point, 3>>& triangles, const Point& color, int depth,
                std::vector<LavaPatch>& out) {
  Point sum{};
  double area = 0.0;
  Bounds bounds;
  for (const auto& corners : triangles) {
    const Point face = cross(subtract(corners[2], corners[0]), subtract(corners[1], corners[0]));
    area += std::sqrt(dot(face, face));
    for (size_t axis = 0; axis < 3; ++axis) {
      sum[axis] += face[axis];
      for (const auto& corner : corners) {
        bounds.low[axis] = std::min(bounds.low[axis], corner[axis]);
        bounds.high[axis] = std::max(bounds.high[axis], corner[axis]);
      }
    }
  }
  const float length = std::sqrt(dot(sum, sum));
  if (length < 1.f) {
    return;
  }
  const Point z = scale(sum, 1.f / length);
  const Point across = std::abs(z[1]) > 0.95f ? Point{1.f, 0.f, 0.f} : cross({0.f, 1.f, 0.f}, z);
  const Point flat = subtract(across, scale(z, dot(across, z)));
  const Point x = scale(flat, 1.f / std::sqrt(dot(flat, flat)));
  const Point y = cross(z, x);
  const std::array axes{x, y, z};
  Point low{INFINITY, INFINITY, INFINITY};
  Point high{-INFINITY, -INFINITY, -INFINITY};
  for (const auto& corners : triangles) {
    for (const auto& corner : corners) {
      for (size_t axis = 0; axis < 3; ++axis) {
        const float value = dot(corner, axes[axis]);
        low[axis] = std::min(low[axis], value);
        high[axis] = std::max(high[axis], value);
      }
    }
  }
  const float covered = 2.f * (high[0] - low[0]) * (high[1] - low[1]);
  if (depth < LavaSplits && (length < area * LavaFlatness || area < covered * LavaFill)) {
    size_t axis = 0;
    for (size_t i = 1; i < 3; ++i) {
      if (bounds.high[i] - bounds.low[i] > bounds.high[axis] - bounds.low[axis]) {
        axis = i;
      }
    }
    const float middle = (bounds.low[axis] + bounds.high[axis]) * 0.5f;
    for (const float side : {1.f, -1.f}) {
      std::vector<std::array<Point, 3>> kept;
      for (const auto& corners : triangles) {
        std::vector<Point> polygon;
        for (size_t i = 0; i < 3; ++i) {
          const Point& a = corners[i];
          const Point& b = corners[(i + 1) % 3];
          const float da = (a[axis] - middle) * side;
          const float db = (b[axis] - middle) * side;
          if (da >= 0.f) {
            polygon.push_back(a);
          }
          if ((da > 0.f && db < 0.f) || (da < 0.f && db > 0.f)) {
            const float share = da / (da - db);
            polygon.push_back({a[0] + (b[0] - a[0]) * share, a[1] + (b[1] - a[1]) * share, a[2] + (b[2] - a[2]) * share});
          }
        }
        for (size_t i = 2; i < polygon.size(); ++i) {
          kept.push_back({polygon[0], polygon[i - 1], polygon[i]});
        }
      }
      split_lava(kept, color, depth + 1, out);
    }
    return;
  }
  const float height = (low[2] + high[2]) * 0.5f;
  LavaPatch patch{.place = {.u = scale(x, high[0] - low[0]),
                            .v = scale(y, high[1] - low[1]),
                            .slack = (high[2] - low[2]) * 0.5f + LavaSlack},
                  .color = color};
  for (size_t axis = 0; axis < 3; ++axis) {
    patch.place.corner[axis] = x[axis] * low[0] + y[axis] * low[1] + z[axis] * height;
  }
  out.push_back(patch);
}

bool join_lava(LavaPatch& a, const LavaPatch& b) {
  const auto near = [](float left, float right) { return std::abs(left - right) <= LavaSlack; };
  const auto& first = a.place;
  const auto& second = b.place;
  if (a.color != b.color || !near(first.corner[1], second.corner[1]) || !near(first.u[0], dot(first.u, first.u) / std::max(first.u[0], 1.f)) ||
      !near(second.u[0], dot(second.u, second.u) / std::max(second.u[0], 1.f)) || first.v[2] * second.v[2] <= 0.f) {
    return false;
  }
  if (near(first.corner[0], second.corner[0]) && near(first.u[0], second.u[0])) {
    if (near(first.corner[2] + first.v[2], second.corner[2])) {
      a.place.v[2] += second.v[2];
      return true;
    }
    if (near(second.corner[2] + second.v[2], first.corner[2])) {
      a.place.corner[2] = second.corner[2];
      a.place.v[2] += second.v[2];
      return true;
    }
  }
  if (near(first.corner[2], second.corner[2]) && near(first.v[2], second.v[2])) {
    if (near(first.corner[0] + first.u[0], second.corner[0])) {
      a.place.u[0] += second.u[0];
      return true;
    }
    if (near(second.corner[0] + second.u[0], first.corner[0])) {
      a.place.corner[0] = second.corner[0];
      a.place.u[0] += second.u[0];
      return true;
    }
  }
  return false;
}

void place_lava() {
  auto& patches = sScene.scene->lava;
  bool joined = true;
  while (joined) {
    joined = false;
    for (size_t i = 0; i < patches.size(); ++i) {
      for (size_t j = i + 1; j < patches.size();) {
        if (join_lava(patches[i], patches[j])) {
          patches.erase(patches.begin() + static_cast<ptrdiff_t>(j));
          joined = true;
        } else {
          ++j;
        }
      }
    }
  }
  const Point eye{sScene.inverseView.m[0][3], sScene.inverseView.m[1][3], sScene.inverseView.m[2][3]};
  const auto importance = [&eye](const LavaPatch& patch) {
    const auto& place = patch.place;
    const Point from = subtract(eye, place.corner);
    const float us = dot(place.u, place.u);
    const float vs = dot(place.v, place.v);
    const float a = std::clamp(dot(from, place.u) / std::max(us, 1.f), 0.f, 1.f);
    const float b = std::clamp(dot(from, place.v) / std::max(vs, 1.f), 0.f, 1.f);
    const Point away = subtract(subtract(from, scale(place.u, a)), scale(place.v, b));
    return std::sqrt(us * vs) / (dot(away, away) + LavaNear);
  };
  if (patches.size() > LavaLimit) {
    std::ranges::sort(patches, std::ranges::greater{}, importance);
    patches.resize(LavaLimit);
  }
  auto& table = sScene.scene->lights;
  table.lavaCount = static_cast<uint32_t>(patches.size());
  for (size_t i = 0; i < patches.size(); ++i) {
    table.lava[i] = patches[i].place;
    table.lavaColor = patches[i].color;
  }
}

bool changes_shape(const void* positionArray, const Mesh& mesh) {
  const std::array<uint64_t, 2> source{reinterpret_cast<uintptr_t>(positionArray),
                                       sScene.occurrences[positionArray]++};
  const uint64_t key = hash_data(mesh.indices, XXH3_64bits(source.data(), sizeof(source)));
  const auto [it, inserted] = sScene.tracked.try_emplace(key, Tracked{.hash = mesh.hash, .seen = sScene.frame});
  auto& tracked = it->second;
  tracked.seen = sScene.frame;
  if (tracked.hash != mesh.hash) {
    tracked.hash = mesh.hash;
    tracked.changed = sScene.frame;
  }
  return tracked.changed != 0 && tracked.changed + DynamicFrames > sScene.frame;
}

template <class T>
uint32_t find_or_add(std::vector<T>& list, const T& value) {
  const auto it = std::find(list.rbegin(), list.rend(), value);
  if (it != list.rend()) {
    return static_cast<uint32_t>(list.rend() - it - 1);
  }
  list.push_back(value);
  return static_cast<uint32_t>(list.size() - 1);
}

void add_mesh(const Object& object, uint32_t matrix) {
  auto mesh = std::make_shared<Mesh>();
  std::vector<Surface> surfaces;
  std::vector<uint32_t> bases(object.draws.size());
  const bool layered = !object.layerUvs.empty() && std::ranges::any_of(object.draws, [&](const ObjectDraw& draw) {
    return (matrix == WorldSpace || draw.matrix == matrix) && object.surfaces[draw.surface].blend != 0;
  });
  size_t vertexCount = 0;
  size_t indexTotal = 0;
  for (const auto& draw : object.draws) {
    if (matrix == WorldSpace || draw.matrix == matrix) {
      vertexCount += draw.vertexCount;
      indexTotal += draw.indexCount;
    }
  }
  mesh->positions.reserve(vertexCount);
  mesh->uvs.reserve(vertexCount);
  mesh->layerUvs.reserve(layered ? vertexCount : 0);
  mesh->colors.reserve(object.colors.empty() ? 0 : vertexCount);
  mesh->normals.reserve(object.normals.empty() ? 0 : vertexCount);
  mesh->indices.reserve(indexTotal);
  for (size_t i = 0; i < object.draws.size(); ++i) {
    const auto& draw = object.draws[i];
    if (matrix != WorldSpace && draw.matrix != matrix) {
      continue;
    }
    bases[i] = static_cast<uint32_t>(mesh->positions.size()) - draw.firstVertex;
    for (uint32_t vertex = draw.firstVertex; vertex < draw.firstVertex + draw.vertexCount; ++vertex) {
      const auto& position = object.positions[vertex];
      mesh->positions.push_back(matrix == WorldSpace && draw.matrix != WorldSpace
                                    ? transform(object.matrices[draw.matrix], position)
                                    : position);
      mesh->uvs.push_back(object.uvs[vertex]);
      if (layered) {
        mesh->layerUvs.push_back(object.layerUvs[vertex]);
      }
      if (!object.colors.empty()) {
        mesh->colors.push_back(object.colors[vertex]);
      }
      if (!object.normals.empty()) {
        mesh->normals.push_back(pack_normal(matrix == WorldSpace && draw.matrix != WorldSpace
                                                ? rotate(object.matrices[draw.matrix], object.normals[vertex])
                                                : object.normals[vertex]));
      }
    }
  }
  if (std::ranges::all_of(mesh->normals, [](uint32_t normal) { return normal == 0; })) {
    mesh->normals.clear();
  }
  if (std::ranges::all_of(mesh->colors, [](uint32_t color) { return color == UINT32_MAX; })) {
    mesh->colors.clear();
  }
  for (uint32_t surface = 0; surface < object.surfaces.size(); ++surface) {
    const auto firstIndex = static_cast<uint32_t>(mesh->indices.size());
    for (size_t i = 0; i < object.draws.size(); ++i) {
      const auto& draw = object.draws[i];
      if (draw.surface != surface || (matrix != WorldSpace && draw.matrix != matrix)) {
        continue;
      }
      for (uint32_t index = draw.firstIndex; index < draw.firstIndex + draw.indexCount; ++index) {
        mesh->indices.push_back(bases[i] + object.indices[index]);
      }
    }
    const auto indexCount = static_cast<uint32_t>(mesh->indices.size()) - firstIndex;
    if (indexCount != 0) {
      mesh->parts.push_back({firstIndex, indexCount, (object.surfaces[surface].flags & SurfaceAlphaTest) == 0});
      surfaces.push_back(object.surfaces[surface]);
    }
  }
  Matrix placement{{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}}};
  if (matrix != WorldSpace) {
    placement = object.matrices[matrix];
  }
  mesh->hash = hash_mesh(*mesh);
  mesh->dynamic = matrix == WorldSpace || changes_shape(object.positionArray, *mesh);
  if (!sScene.placed.insert(XXH3_64bits_withSeed(&placement, sizeof(placement), mesh->hash)).second) {
    ++sScene.counts.duplicates;
    return;
  }
  Instance instance{.mesh = std::move(mesh), .surfaces = std::move(surfaces), .mask = MaskObject | MaskSolid};
  std::memcpy(&instance.transform, &placement, sizeof(instance.transform));
  sScene.scene->instances.push_back(std::move(instance));
  sScene.sources.push_back(object.positionArray);
}

void close_object() {
  auto& object = sScene.object;
  if (object.skinned) {
    add_mesh(object, WorldSpace);
  } else {
    for (uint32_t matrix = 0; matrix < object.matrices.size(); ++matrix) {
      add_mesh(object, matrix);
    }
  }
  object.skinned = false;
  object.positions.clear();
  object.uvs.clear();
  object.layerUvs.clear();
  object.colors.clear();
  object.normals.clear();
  object.indices.clear();
  object.draws.clear();
  object.matrices.clear();
  object.surfaces.clear();
}

bool solid(const CapturedDraw& draw) {
  const float x = draw.projection[0][0];
  const float y = draw.projection[1][1];
  return !draw.offscreen && draw.depthWrite && draw.colorWrite && (!draw.blend || draw.alphaTest) &&
         draw.projection[3][2] != 0.f && draw.projection[3][3] == 0.f &&
         std::abs(x - sScene.projection[0]) <= ProjectionTolerance * std::abs(x) &&
         std::abs(y - sScene.projection[1]) <= ProjectionTolerance * std::abs(y);
}

uint32_t add_lighting(const LightingHeader& header, const std::vector<SurfaceLight>& lights) {
  constexpr size_t Words = sizeof(uint32_t);
  const uint64_t hash = XXH3_64bits_withSeed(lights.data(), lights.size() * sizeof(SurfaceLight),
                                             XXH3_64bits(&header, sizeof(header)));
  auto& table = sScene.scene->lighting;
  const auto [it, inserted] = sScene.lightings.try_emplace(hash, static_cast<uint32_t>(table.size()));
  if (inserted) {
    table.resize(table.size() + (sizeof(header) + lights.size() * sizeof(SurfaceLight)) / Words);
    std::memcpy(&table[it->second], &header, sizeof(header));
    if (!lights.empty()) {
      std::memcpy(&table[it->second + sizeof(header) / Words], lights.data(), lights.size() * sizeof(SurfaceLight));
    }
  }
  return it->second;
}

void add_lights(std::vector<SurfaceLight>& out, const aurora::gx::CapturedLighting& lighting, bool relative) {
  for (uint32_t i = 0; i < lighting.lightCount; ++i) {
    const auto& in = lighting.lights[i];
    SurfaceLight light{.position = rotate(sScene.inverseView, std::to_array(in.position)),
                       .direction = rotate(sScene.inverseView, std::to_array(in.direction)),
                       .color = {in.color[0], in.color[1], in.color[2]},
                       .angle = {in.angle[0], in.angle[1], in.angle[2]},
                       .fade = {in.distance[0], in.distance[1], in.distance[2]}};
    for (int axis = 0; axis < 3 && !relative; ++axis) {
      light.position[axis] += sScene.inverseView.m[axis][3];
    }
    out.push_back(light);
  }
}

void add_shine(Surface& surface, LightingHeader& header, std::vector<SurfaceLight>& lights,
               const aurora::gx::CapturedShading& shading) {
  const auto& shine = *shading.shine;
  const uint32_t channel = std::min(shading.shineChannel, 2u);
  header.shineChannel = channel;
  header.shineWrap = wrap_index(shine.wrapS, shine.wrapT);
  header.shineTinted = shading.shineTinted ? 1 : 0;
  header.shineAlpha = shading.shineAlpha;
  surface.shineTexture = {shine.texture, shine.textureWidth, shine.textureHeight, shine.textureFormat};
  for (uint32_t i = 0; i < shine.lightCount; ++i) {
    const auto& in = shine.lights[i];
    const float strength = in.color[channel] * shine.material[channel];
    if (strength > 0.f) {
      ++header.shineCount;
      lights.push_back({.position = rotate(sScene.inverseView, std::to_array(in.position)),
                        .direction = {strength, shine.diffuse[i], 0.f},
                        .angle = std::to_array(in.angle),
                        .fade = std::to_array(in.distance)});
    }
  }
}

void shade(Surface& surface, const aurora::gx::CapturedShading& shading) {
  const auto& vertex = shading.vertex;
  for (int axis = 0; axis < 3; ++axis) {
    surface.ambient[axis] = std::min(vertex.ambient[axis], 1.f) * vertex.material[axis];
  }
  if (vertex.lightCount == 0 && shading.texture == nullptr && shading.shine == nullptr) {
    return;
  }
  LightingHeader header{.kind = FH_VK_LIT_OBJECT | (vertex.diffuse ? LightingVertexDiffuse : 0),
                        .vertexCount = vertex.lightCount};
  std::vector<SurfaceLight> lights;
  std::copy_n(vertex.material, 3, header.vertexMaterial.begin());
  std::copy_n(vertex.ambient, 3, header.vertexAmbient.begin());
  add_lights(lights, vertex, false);
  if (shading.texture != nullptr) {
    const auto& texture = *shading.texture;
    header.kind |= texture.diffuse ? LightingPixelDiffuse : 0;
    header.pixelCount = texture.lightCount;
    for (int axis = 0; axis < 3; ++axis) {
      header.pixelMaterial[axis] = texture.material[axis] * shading.textureScale[axis];
      header.pixelAmbient[axis] = texture.ambient[axis];
      surface.ambient[axis] += std::min(texture.ambient[axis], 1.f) * header.pixelMaterial[axis];
    }
    add_lights(lights, texture, true);
  }
  if (shading.shine != nullptr) {
    add_shine(surface, header, lights, shading);
  }
  surface.lighting = add_lighting(header, lights);
}

void shade_again(Surface& surface, const aurora::gx::CapturedShading& shading) {
  auto& last = sScene.lastShade;
  if (!last || !(last->shading == shading)) {
    last = LastShade{.shading = shading};
    shade(last->surface, shading);
  }
  surface.ambient = last->surface.ambient;
  surface.lighting = last->surface.lighting;
  surface.shineTexture = last->surface.shineTexture;
}

uint32_t pack_swap(const uint8_t (&swap)[3]) { return (swap[0] | swap[1] << 2 | swap[2] << 4) ^ SwapNone; }

void add_layer(Surface& surface, const aurora::gx::CapturedLayer& layer) {
  constexpr std::array<uint32_t, 4> Blends{0, BlendOver, BlendAdd, BlendMultiply};
  if (layer.blend == aurora::gx::LayerBlend::None) {
    return;
  }
  surface.blend = Blends[static_cast<size_t>(layer.blend)] | (layer.lit ? BlendLit : 0);
  surface.layerTexture = {layer.texture, layer.textureWidth, layer.textureHeight, layer.textureFormat};
  surface.layerScroll = {layer.uvMatrix[0][2], layer.uvMatrix[1][2]};
  surface.flags |= wrap_index(layer.wrapS, layer.wrapT) << SurfaceLayerWrapShift;
  surface.swaps |= pack_swap(layer.swap) << SwapLayerShift;
}

uint32_t light_terrain(const FhVkSurface& source, const std::array<float, 3>& offset) {
  FhVkSurfaceLights found{};
  sScene.light(&source, offset.data(), &found);
  const bool addsOnly = found.kind == FH_VK_LIT_ADDED || found.kind == FH_VK_LIT_TRACED;
  if (found.kind == FH_VK_LIT_OBJECT || (found.count == 0 && addsOnly)) {
    return NoLighting;
  }
  std::vector<SurfaceLight> lights;
  for (uint32_t i = 0; i < found.count; ++i) {
    const auto& in = found.lights[i];
    lights.push_back({.position = {in.position[0], in.position[1], in.position[2]},
                      .color = {in.color[0], in.color[1], in.color[2]},
                      .angle = {in.range, in.reach, 0.f},
                      .fade = {in.attenuation[0], in.attenuation[1], in.attenuation[2]}});
  }
  return add_lighting({.kind = found.kind, .pixelCount = found.count}, lights);
}

uint32_t scale_color(uint32_t color, const float (&scale)[4]) {
  uint32_t out = 0;
  for (uint32_t channel = 0; channel < 4; ++channel) {
    const float value = static_cast<float>(color >> (channel * 8) & 255u) * scale[channel];
    out |= static_cast<uint32_t>(std::clamp(value, 0.f, 255.f) + 0.5f) << (channel * 8);
  }
  return out;
}

void add_draw(const CapturedDraw& draw) {
  ++sScene.counts.draws;
  if (!solid(draw) || draw.indices.empty()) {
    ++sScene.counts.skipped;
    return;
  }
  auto& object = sScene.object;
  if (object.positionArray != draw.positionArray) {
    close_object();
    object.positionArray = draw.positionArray;
  }
  std::array<Matrix, 10> world;
  std::array<Matrix, 10> turned;
  if (draw.multipleMatrices) {
    for (size_t i = 0; i < world.size(); ++i) {
      world[i] = multiply(sScene.inverseView, draw.matrices[i]);
      turned[i] = multiply(sScene.inverseView, draw.normalMatrices[i]);
    }
    object.skinned = true;
  }
  ObjectDraw out{.firstVertex = static_cast<uint32_t>(object.positions.size()),
                 .vertexCount = static_cast<uint32_t>(draw.vertices.size()),
                 .firstIndex = static_cast<uint32_t>(object.indices.size()),
                 .indexCount = static_cast<uint32_t>(draw.indices.size()),
                 .matrix = WorldSpace};
  if (!draw.multipleMatrices) {
    out.matrix =
        find_or_add(object.matrices, multiply(sScene.inverseView, draw.matrices[draw.vertices.front().matrix]));
  }
  const size_t vertexCount = out.firstVertex + draw.vertices.size();
  object.positions.resize(vertexCount);
  object.uvs.resize(vertexCount);
  if (sScene.shading) {
    object.layerUvs.resize(vertexCount);
    object.colors.resize(vertexCount);
  }
  if (sScene.normals) {
    object.normals.resize(vertexCount);
  }
  for (size_t i = 0; i < draw.vertices.size(); ++i) {
    const auto& vertex = draw.vertices[i];
    const size_t target = out.firstVertex + i;
    const auto position = std::to_array(vertex.position);
    object.positions[target] = draw.multipleMatrices ? transform(world[vertex.matrix], position) : position;
    object.uvs[target] = {vertex.uv[0], vertex.uv[1]};
    if (sScene.shading) {
      object.layerUvs[target] = {vertex.layerUv[0], vertex.layerUv[1]};
      object.colors[target] = vertex.color;
    }
    if (sScene.normals) {
      const auto normal = std::to_array(vertex.normal);
      object.normals[target] = draw.multipleMatrices ? rotate(turned[vertex.matrix], normal) : normal;
    }
  }
  object.indices.resize(out.firstIndex + draw.indices.size());
  for (size_t i = 0; i < draw.indices.size(); ++i) {
    object.indices[out.firstIndex + i] = out.firstVertex + draw.indices[i];
  }
  Surface surface{.texture = {draw.texture, draw.textureWidth, draw.textureHeight, draw.textureFormat},
                  .flags = (draw.alphaTest ? SurfaceAlphaTest : 0) | wrap_flags(draw.wrapS, draw.wrapT),
                  .alphaReference = draw.alphaReference};
  std::memcpy(surface.uvMatrix.data(), draw.uvMatrix, sizeof(draw.uvMatrix));
  if (draw.shading != nullptr) {
    shade_again(surface, *draw.shading);
    surface.swaps = pack_swap(draw.swap);
    surface.tint = draw.tint[3] > 0.f ? scale_color(UINT32_MAX, draw.tint) : 0;
    add_layer(surface, draw.layer);
  }
  out.surface = find_or_add(object.surfaces, surface);
  object.draws.push_back(out);
}

void capture_draw(const CapturedDraw& draw, void*) {
  add_draw(draw);
  if (!sScene.hidden) {
    sScene.captureMs +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - draw.started).count();
  }
}

void capture_sky(const CapturedDraw& draw, void*) {
  if (draw.offscreen || draw.depthWrite || !draw.colorWrite || !draw.blend || draw.multipleMatrices ||
      draw.texture == nullptr || draw.shading == nullptr || draw.projection[3][2] == 0.f ||
      draw.projection[3][3] != 0.f) {
    return;
  }
  Matrix matrix;
  std::memcpy(&matrix, draw.matrices[draw.vertices.front().matrix], sizeof(matrix));
  const TextureKey texture{draw.texture, draw.textureWidth, draw.textureHeight, draw.textureFormat};
  if (sScene.sky.empty() || !(sScene.sky.back().layer.texture == texture) || !(sScene.sky.back().matrix == matrix)) {
    auto& mesh = sScene.sky.emplace_back(SkyMesh{.matrix = matrix, .showFront = draw.showFront, .showBack = draw.showBack, .layer = {.texture = texture}});
    mesh.layer.wrap = wrap_index(draw.wrapS, draw.wrapT);
    mesh.layer.fog = draw.fog;
    mesh.layer.opacity = draw.opacity;
    mesh.layer.tint = std::to_array(draw.tint);
    mesh.layer.fade = draw.fade;
    for (size_t axis = 0; axis < 3; ++axis) {
      mesh.layer.color[axis] = std::min(draw.shading->vertex.ambient[axis], 1.f) * draw.shading->vertex.material[axis];
    }
  }
  for (const uint32_t index : draw.indices) {
    const auto& vertex = draw.vertices[index];
    const auto place_uv = [&vertex](const float (&m)[2][3]) {
      return std::array{m[0][0] * vertex.uv[0] + m[0][1] * vertex.uv[1] + m[0][2],
                        m[1][0] * vertex.uv[0] + m[1][1] * vertex.uv[1] + m[1][2]};
    };
    sScene.sky.back().layer.vertices.push_back(
        {{vertex.position[0], vertex.position[1], vertex.position[2]},
         place_uv(draw.uvMatrix),
         place_uv(draw.fadeMatrix),
         vertex.color});
  }
}

void capture_effect(const CapturedDraw& draw, void*) {
  if (draw.offscreen || !draw.colorWrite || !draw.depthTest || draw.indices.empty() || draw.shading == nullptr ||
      draw.projection[3][2] == 0.f || draw.projection[3][3] != 0.f) {
    return;
  }
  auto& effects = sScene.effects;
  const auto first = static_cast<uint32_t>(effects.positions.size());
  bool visible = false;
  for (const auto& vertex : draw.vertices) {
    const Matrix world = multiply(sScene.inverseView, draw.matrices[vertex.matrix]);
    const uint32_t color = scale_color(vertex.color, draw.scale);
    visible |= (color & AlphaMask) != 0;
    effects.positions.push_back(transform(world, {vertex.position[0], vertex.position[1], vertex.position[2]}));
    effects.uvs.push_back({vertex.uv[0], vertex.uv[1]});
    effects.colors.push_back(color);
  }
  if (!visible) {
    effects.positions.resize(first);
    effects.uvs.resize(first);
    effects.colors.resize(first);
    return;
  }
  Surface surface{.texture = {draw.texture, draw.textureWidth, draw.textureHeight, draw.textureFormat},
                  .flags = (draw.alphaTest ? SurfaceAlphaTest : 0) | wrap_flags(draw.wrapS, draw.wrapT),
                  .alphaReference = draw.alphaReference,
                  .blend = draw.additive ? BlendAdd : 0};
  std::memcpy(surface.uvMatrix.data(), draw.uvMatrix, sizeof(draw.uvMatrix));
  const uint32_t part = find_or_add(effects.surfaces, surface);
  effects.indices.resize(effects.surfaces.size());
  for (const uint32_t index : draw.indices) {
    effects.indices[part].push_back(first + index);
  }
}

void add_effects() {
  auto effects = std::exchange(sScene.effects, {});
  if (effects.surfaces.empty()) {
    return;
  }
  auto mesh = std::make_shared<Mesh>();
  mesh->dynamic = true;
  mesh->positions = std::move(effects.positions);
  mesh->uvs = std::move(effects.uvs);
  mesh->colors = std::move(effects.colors);
  for (const auto& indices : effects.indices) {
    mesh->parts.push_back({static_cast<uint32_t>(mesh->indices.size()), static_cast<uint32_t>(indices.size()), false});
    mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
  }
  mesh->hash = hash_mesh(*mesh);
  sScene.scene->instances.push_back(
      {.mesh = std::move(mesh),
       .surfaces = std::move(effects.surfaces),
       .transform = {{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}}},
       .mask = MaskEffect});
}

void drop_hidden(SkyMesh& mesh) {
  auto& vertices = mesh.layer.vertices;
  size_t kept = 0;
  for (size_t i = 0; i + 2 < vertices.size(); i += 3) {
    const auto& a = vertices[i].position;
    const auto& b = vertices[i + 1].position;
    const auto& c = vertices[i + 2].position;
    const float volume = a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) +
                         a[2] * (b[0] * c[1] - b[1] * c[0]);
    if (volume > 0.f ? mesh.showFront : mesh.showBack) {
      std::copy_n(vertices.begin() + i, 3, vertices.begin() + kept);
      kept += 3;
    }
  }
  vertices.resize(kept);
}

void add_sky_layers(const Matrix& inverseView) {
  for (auto& mesh : sScene.sky) {
    auto& vertices = mesh.layer.vertices;
    const Matrix world = multiply(inverseView, mesh.matrix.m);
    for (auto& vertex : vertices) {
      vertex.position = transform(world, vertex.position);
      for (size_t axis = 0; axis < 3; ++axis) {
        vertex.position[axis] -= inverseView.m[axis][3];
      }
    }
    drop_hidden(mesh);
    if (!vertices.empty()) {
      sScene.environment.layers.push_back(std::move(mesh.layer));
    }
  }
  sScene.sky.clear();
}

void print_mask(const char* name, const MaskStats& stats) {
  if (stats.frames == 0 && stats.failures == 0) {
    return;
  }
  const double timed = static_cast<double>(std::max<uint64_t>(stats.timed, 1));
  const bool passed = stats.failures == 0;
  sScene.failed |= !passed;
  std::printf("[vk] %s %s: %llu frames, %llu failed; gpu rays %.3f ms, smooth %.3f ms, finish %.3f ms\n", name,
              passed ? "ok" : "FAILED", static_cast<unsigned long long>(stats.frames),
              static_cast<unsigned long long>(stats.failures), stats.gpuMs[0] / timed, stats.gpuMs[1] / timed,
              stats.gpuMs[2] / timed);
}

void print_stats() {
  const auto& counts = sScene.counts;
  if (!sScene.builder || counts.frames == 0) {
    std::printf("[vk] scene FAILED: no frames\n");
    sScene.failed = true;
    return;
  }
  const auto& stats = sScene.builder->stats();
  const double frames = static_cast<double>(std::max<uint64_t>(stats.frames, 1));
  const bool ok = stats.failures == 0 && stats.frames != 0 && validation_errors() == 0;
  sScene.failed |= !ok;
  std::printf("[vk] scene %s: %llu frames, %u instances (%u terrain, %u changing), %u parts (%u alpha), %u triangles\n",
              ok ? "ok" : "FAILED", static_cast<unsigned long long>(stats.frames), stats.instances,
              stats.terrainInstances, stats.dynamicInstances, stats.geometries, stats.alphaGeometries, stats.triangles);
  std::printf("[vk] scene builds: %llu cached, %.1f per frame, %u shapes kept, %u textures, %llu MB, %llu failed\n",
              static_cast<unsigned long long>(stats.staticBuilds), static_cast<double>(stats.dynamicBuilds) / frames,
              stats.cached, stats.textures, static_cast<unsigned long long>(stats.reserved >> 20),
              static_cast<unsigned long long>(stats.failures));
  std::printf("[vk] scene time: capture %.3f ms, record %.3f ms, gpu %.3f ms; %.1f draws, %.1f skipped, %.1f repeated\n",
              counts.captureMs / static_cast<double>(counts.frames), stats.cpuMs / frames,
              stats.gpuMs / static_cast<double>(std::max<uint64_t>(stats.gpuFrames, 1)),
              static_cast<double>(counts.draws) / static_cast<double>(counts.frames),
              static_cast<double>(counts.skipped) / static_cast<double>(counts.frames),
              static_cast<double>(counts.duplicates) / static_cast<double>(counts.frames));
  std::printf("[vk] scene off screen: %.1f objects, %.3f ms\n",
              static_cast<double>(counts.hidden) / static_cast<double>(counts.frames),
              counts.hiddenMs / static_cast<double>(counts.frames));
  const auto& textures = sScene.builder->textures();
  std::printf("[vk] scene textures: %llu uploads, %llu unreadable, %llu failed\n",
              static_cast<unsigned long long>(textures.uploads()), static_cast<unsigned long long>(counts.unreadable),
              static_cast<unsigned long long>(textures.failures()));
  sScene.failed |= textures.failures() != 0;
  if (sScene.masks) {
    print_mask("shadows", sScene.masks->stats(Mask::Shadow));
    print_mask("ambient", sScene.masks->stats(Mask::Ambient));
    print_mask("reflections", sScene.masks->stats(Mask::Reflection));
    print_mask("water", sScene.masks->stats(Mask::Water));
    print_mask("lights", sScene.masks->stats(Mask::Light));
    print_mask("lava", sScene.masks->stats(Mask::Lava));
  }
  for (size_t i = 0; i < TimingCount; ++i) {
    const auto timing = static_cast<Timing>(i);
    const auto summary = summarize_timing(timing);
    if (summary.samples != 0) {
      std::printf("[vk] recent %s: median %.3f ms, min %.3f ms, max %.3f ms, %zu frames\n", timing_name(timing),
                  summary.median, summary.minimum, summary.maximum, summary.samples);
    }
  }
  std::fflush(stdout);
}

void stop() {
  if (sScene.enabled) {
    aurora::gfx::synchronize();
    if (sScene.forced) {
      print_stats();
    }
    release_session();
    sScene.audit.reset();
    sScene.masks.reset();
    sScene.builder.reset();
    sScene.scene.reset();
    sScene.blocks.clear();
    sScene.tracked.clear();
    sScene.textures.clear();
    sScene.counts = {};
    clear_timings();
  }
  sScene.enabled = false;
}

bool build_scene(const FrameContext& context, const Scene& scene) {
  if (!sScene.builder) {
    sScene.builder = std::make_unique<SceneBuilder>(context.device);
  }
  return sScene.builder->build(context, scene);
}

template <class T>
uint64_t hash_value(const T& value, uint64_t seed) {
  static_assert(std::is_trivially_copyable_v<T>);
  return XXH3_64bits_withSeed(&value, sizeof(value), seed);
}

uint64_t hash_key(const TextureKey& key, uint64_t seed) {
  return hash_value(std::array<uint64_t, 4>{reinterpret_cast<uintptr_t>(key.data), key.width, key.height, key.format},
                    seed);
}

SceneHash hash_scene(const Scene& scene) {
  SceneHash hash;
  for (const auto& instance : scene.instances) {
    hash.shapes = hash_value(instance.mesh->hash, hash.shapes);
    hash.places = hash_value(instance.mask, hash_value(instance.transform, hash.places));
    for (const auto& surface : instance.surfaces) {
      uint64_t seed = hash_key(surface.shineTexture,
                               hash_key(surface.layerTexture, hash_key(surface.texture, hash.surfaces)));
      seed = hash_value(std::array{surface.flags, surface.alphaReference, surface.blend, surface.swaps, surface.tint}, seed);
      seed = hash_value(surface.layerScroll, hash_value(surface.uvMatrix, seed));
      hash.surfaces = hash_value(surface.lighting, hash_value(surface.ambient, seed));
    }
  }
  hash.lights = hash_data(scene.lighting, XXH3_64bits(&scene.lights, offsetof(LightTable, lights) +
                                                                        scene.lights.count * sizeof(Light)));
  hash.lights = XXH3_64bits_withSeed(scene.lights.lava.data(), scene.lights.lavaCount * sizeof(Lava), hash.lights);
  const auto& environment = scene.environment;
  hash.sky = hash_key(environment.waves, hash_key(environment.clouds, hash_key(environment.gradient, 0)));
  hash.sky = hash_value(environment.tint, hash.sky);
  hash.sky = hash_value(std::array{environment.cloudOffset, environment.waveOffset}, hash.sky);
  hash.sky = hash_value(environment.waveStrength, hash.sky);
  hash.sky = hash_value(environment.heat, hash_key(environment.noise, hash_key(environment.haze, hash.sky)));
  for (const auto& layer : environment.layers) {
    hash.sky = hash_value(layer.tint, hash_value(layer.color, hash_value(layer.opacity, hash.sky)));
    hash.sky = hash_value(layer.fade, hash_value(layer.fog, hash.sky));
    hash.sky = hash_data(layer.vertices, hash.sky);
    hash.sky = hash_key(layer.texture, hash.sky);
  }
  hash.camera = hash_value(sScene.inverseView, 0);
  return hash;
}

std::shared_ptr<const Scene> finish_scene() {
  if (sScene.scene) {
    const Stopwatch watch;
    load_textures();
    sScene.captureMs += watch.ms();
    sScene.counts.captureMs += sScene.captureMs;
    sScene.counts.hiddenMs += sScene.hiddenMs;
    add_timing(Timing::Capture, sScene.captureMs);
    add_timing(Timing::OffScreen, sScene.hiddenMs);
  }
  return std::move(sScene.scene);
}
} // namespace

bool read_audit(AuditResult& result) { return sScene.audit != nullptr && sScene.audit->read(result); }

void release_audit() { sScene.audit.reset(); }

const SceneBuilder* scene_builder() { return sScene.builder.get(); }

std::function<void(const FrameContext&)> take_scene() {
  auto scene = finish_scene();
  if (!scene) {
    return {};
  }
  return [scene = std::move(scene)](const FrameContext& context) {
    const Stopwatch watch;
    build_scene(context, *scene);
    add_timing(Timing::Record, watch.ms());
  };
}

std::function<void(const FrameContext&)> take_masks(MaskViews masks, MaskImages images,
                                                     std::optional<AuditStep> audit) {
  auto scene = finish_scene();
  if (!scene) {
    return {};
  }
  for (auto& view : masks) {
    if (view) {
      std::memcpy(view->inverseView.data(), &sScene.inverseView, sizeof(view->inverseView));
    }
  }
  if (audit) {
    std::memcpy(audit->view.inverseView.data(), &sScene.inverseView, sizeof(audit->view.inverseView));
    foxhollow::audit::add_hash(hash_scene(*scene));
  }
  return [scene = std::move(scene), masks, images, audit](const FrameContext& context) {
    const Stopwatch watch;
    const bool built = build_scene(context, *scene);
    if (!sScene.masks) {
      sScene.masks = std::make_unique<MaskPass>(context.device);
    }
    const bool drawn = sScene.masks->record(context, *sScene.builder, built, masks, images, scene->probes);
    if (audit && drawn) {
      if (!sScene.audit) {
        sScene.audit = std::make_unique<AuditPass>(context.device, *sScene.masks);
      }
      sScene.audit->record(context, *sScene.builder, *audit);
    }
    add_timing(Timing::Record, watch.ms());
  };
}
} // namespace foxhollow::vk

using namespace foxhollow::vk;

extern "C" void fhVkSceneSet(int enabled) {
  stop();
  sScene.forced = enabled != 0;
  sScene.enabled = (sScene.forced || sScene.wanted) && fhVkReady() != 0;
  if (sScene.forced && !sScene.enabled) {
    std::printf("[vk] scene FAILED: not ready\n");
    sScene.failed = true;
  }
}

extern "C" void fhVkSceneUse(int wanted) {
  sScene.wanted = wanted != 0;
  const bool enabled = (sScene.forced || sScene.wanted) && fhVkReady() != 0;
  if (enabled != sScene.enabled) {
    stop();
    sScene.enabled = enabled;
  }
}

extern "C" int fhVkSceneFailed(void) { return sScene.failed; }

extern "C" int fhVkSceneActive(void) { return sScene.enabled && sScene.scene != nullptr; }

extern "C" int fhVkSceneForced(void) { return sScene.forced; }

extern "C" void fhVkSceneBegin(const float* view, const float* projection, int shading, int normals,
                               int enclosed) {
  if (!sScene.enabled) {
    return;
  }
  ++sScene.frame;
  ++sScene.counts.frames;
  sScene.scene = std::make_shared<Scene>();
  sScene.scene->environment = std::exchange(sScene.environment, {});
  sScene.placed.clear();
  sScene.lightings.clear();
  sScene.lastShade.reset();
  sScene.occurrences.clear();
  sScene.sources.clear();
  sScene.characters.clear();
  sScene.lamps.clear();
  sScene.glows.clear();
  sScene.hulls.clear();
  sScene.rooms.clear();
  sScene.shading = shading != 0;
  sScene.normals = sScene.shading || normals != 0;
  sScene.enclosed = enclosed != 0;
  sScene.lastFloors = std::exchange(sScene.floors, {});
  sScene.inverseView = invert(view);
  sScene.projection[0] = projection[0];
  sScene.projection[1] = projection[5];
  sScene.captureMs = 0.0;
  sScene.hiddenMs = 0.0;
  sScene.capturing = true;
  aurora::gx::set_draw_capture(capture_draw, nullptr, true, sScene.shading, sScene.normals, true);
}

extern "C" void fhVkSceneEnd(void) {
  if (!sScene.capturing) {
    return;
  }
  const Stopwatch watch;
  sScene.capturing = false;
  aurora::gx::set_draw_capture(nullptr, nullptr);
  close_object();
  for (size_t i = 0; i < sScene.sources.size(); ++i) {
    if (sScene.characters.contains(sScene.sources[i])) {
      for (auto& surface : sScene.scene->instances[i].surfaces) {
        surface.flags |= SurfaceCharacter;
      }
    }
    if (sScene.lamps.contains(sScene.sources[i])) {
      sScene.scene->instances[i].mask = MaskObject;
    }
    if (sScene.glows.contains(sScene.sources[i])) {
      sScene.scene->instances[i].mask = MaskGlow;
    }
    if (sScene.enclosed && sScene.rooms.contains(sScene.sources[i])) {
      sScene.scene->instances[i].mask = MaskTerrain;
      for (auto& surface : sScene.scene->instances[i].surfaces) {
        surface.flags |= SurfaceIndoor;
      }
    }
    if (sScene.hulls.contains(sScene.sources[i])) {
      for (auto& surface : sScene.scene->instances[i].surfaces) {
        surface.flags |= SurfaceHull;
      }
    }
  }
  for (auto& instance : sScene.scene->instances) {
    for (auto& surface : instance.surfaces) {
      surface.flags |= (instance.mask == MaskGlow ? LitNone : LitObject) << SurfaceLitShift;
    }
  }
  std::erase_if(sScene.tracked,
                [](const auto& entry) { return entry.second.seen + DynamicFrames < sScene.frame; });
  sScene.captureMs += watch.ms();
}

extern "C" void fhVkSceneMarkCharacter(const void* positions) {
  if (sScene.capturing && positions != nullptr) {
    sScene.characters.insert(positions);
  }
}

extern "C" int fhVkSceneContains(const void* positions) {
  return positions != nullptr && std::ranges::find(sScene.sources, positions) != sScene.sources.end();
}

extern "C" void fhVkSceneMarkHull(const void* positions) {
  if (sScene.capturing && positions != nullptr) {
    sScene.hulls.insert(positions);
  }
}

extern "C" void fhVkSceneMarkRoom(const void* positions) {
  if (sScene.capturing && positions != nullptr) {
    sScene.rooms.insert(positions);
  }
}

extern "C" void fhVkSceneMarkLamp(const void* positions) {
  if (sScene.capturing && positions != nullptr) {
    sScene.lamps.insert(positions);
  }
}

extern "C" void fhVkSceneMarkGlow(const void* positions) {
  if (sScene.capturing && positions != nullptr) {
    sScene.glows.insert(positions);
  }
}

extern "C" void fhVkSceneHidden(int enabled) {
  if (!sScene.capturing) {
    return;
  }
  aurora::gx::set_draw_capture(capture_draw, nullptr, enabled == 0, sScene.shading, sScene.normals, true);
  sScene.hidden = enabled != 0;
  if (sScene.hidden) {
    sScene.hiddenWatch = {};
  } else {
    sScene.hiddenMs += sScene.hiddenWatch.ms();
  }
}

extern "C" int fhVkSceneBeginEffects(void) {
  if (!sScene.enabled || !sScene.scene || !sScene.shading) {
    return 0;
  }
  sScene.effectWatch = {};
  sScene.effects = {};
  aurora::gx::set_draw_capture(capture_effect, nullptr, false, true);
  return 1;
}

extern "C" void fhVkSceneAddGlow(const FhVkTexture* texture, const float* position, float radius, const float* color) {
  constexpr std::array<std::array<float, 2>, 4> Corners{{{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}}};
  auto& effects = sScene.effects;
  const auto first = static_cast<uint32_t>(effects.positions.size());
  const float scale[4]{color[0], color[1], color[2], color[3]};
  const uint32_t packed = scale_color(UINT32_MAX, scale);
  if (radius <= 0.f || (packed & AlphaMask) == 0) {
    return;
  }
  for (const auto& corner : Corners) {
    std::array<float, 3> place{position[0], position[1], position[2]};
    for (size_t axis = 0; axis < 3; ++axis) {
      const float turn = axis == 1 ? -radius : radius;
      place[axis] += turn * ((corner[0] * 2.f - 1.f) * sScene.inverseView.m[axis][0] +
                             (corner[1] * 2.f - 1.f) * sScene.inverseView.m[axis][1]);
    }
    effects.positions.push_back(place);
    effects.uvs.push_back(corner);
    effects.colors.push_back(packed);
  }
  effects.surfaces.push_back({.texture = texture_key(*texture),
                              .flags = wrap_flags(texture->wrapS, texture->wrapT),
                              .ambient = {radius, 0.f, 0.f},
                              .blend = BlendGlow});
  effects.indices.push_back({first, first + 1, first + 2, first, first + 2, first + 3});
}

extern "C" void fhVkSceneEndEffects(void) {
  aurora::gx::set_draw_capture(nullptr, nullptr);
  add_effects();
  sScene.captureMs += sScene.effectWatch.ms();
}

extern "C" void fhVkSceneCountHidden(void) { ++sScene.counts.hidden; }

extern "C" int fhVkSceneHasBlock(const void* block) { return sScene.blocks.contains(block); }

extern "C" int fhVkSceneFloors(float* low, float* high) {
  *low = INFINITY;
  *high = -INFINITY;
  for (const auto& floor : sScene.lastFloors) {
    *low = std::min(*low, floor.low[1]);
    *high = std::max(*high, floor.high[1]);
  }
  return *low <= *high;
}

extern "C" void fhVkSceneSetTerrainColor(float red, float green, float blue) {
  sScene.terrainColor = {red, green, blue};
}

extern "C" void fhVkSceneAnimate(void (*animate)(const void*, FhVkSurface*)) { sScene.animate = animate; }

extern "C" void fhVkSceneLightTerrain(void (*light)(const FhVkSurface*, const float*, FhVkSurfaceLights*)) {
  sScene.light = light;
}

extern "C" void fhVkSceneBeginSky(void) {
  sScene.environment = {};
  sScene.sky.clear();
  if (sScene.enabled && sScene.shading) {
    aurora::gx::set_draw_capture(capture_sky, nullptr, true, true);
  }
}

extern "C" void fhVkSceneEndSky(const float* view) {
  if (sScene.enabled && sScene.shading) {
    aurora::gx::set_draw_capture(nullptr, nullptr);
    add_sky_layers(invert(view));
  }
}

extern "C" void fhVkSceneSetSky(const FhVkSky* sky) {
  auto& environment = sScene.environment;
  environment.gradient = texture_key(sky->gradient);
  std::ranges::copy(sky->tint, environment.tint.begin());
  environment.clouds = texture_key(sky->clouds);
  environment.cloudWrap = wrap_index(sky->clouds.wrapS, sky->clouds.wrapT);
  environment.cloudOffset = {sky->cloudOffset[0], sky->cloudOffset[1]};
}

extern "C" int fhVkSceneLava(void) { return sScene.scene && sScene.scene->lights.lavaCount != 0; }

extern "C" void fhVkSceneSetLights(const FhVkLight* lights, uint32_t count, float brightness) {
  if (!sScene.scene) {
    return;
  }
  const auto& color = sScene.terrainColor;
  auto& table = sScene.scene->lights;
  table.count = std::min(count, LightLimit);
  table.brightness = brightness;
  table.ambient = std::max({color[0], color[1], color[2]});
  static_assert(sizeof(FhVkLight) == sizeof(Light));
  std::memcpy(table.lights.data(), lights, table.count * sizeof(Light));
  place_lava();
}

extern "C" void fhVkSceneSetProbes(const FhVkProbe* probes, uint32_t count) {
  static_assert(sizeof(FhVkProbe) == sizeof(Probe) && FH_VK_PROBE_LIMIT == ProbeLimit);
  if (sScene.scene) {
    sScene.scene->probes.resize(std::min(count, ProbeLimit));
    std::memcpy(sScene.scene->probes.data(), probes, sScene.scene->probes.size() * sizeof(Probe));
  }
}

extern "C" void fhVkSceneSetWater(const FhVkWater* water) {
  auto& environment = sScene.environment;
  environment.waves = texture_key(water->waves);
  environment.waveOffset = {water->scroll[0], water->scroll[1]};
  environment.waveStrength = water->strength;
}

extern "C" void fhVkSceneSetHeat(const FhVkHeat* heat) {
  auto& environment = sScene.environment;
  environment.haze = texture_key(heat->haze);
  environment.noise = texture_key(heat->noise);
  environment.hazeWrap = wrap_index(heat->haze.wrapS, heat->haze.wrapT);
  environment.noiseWrap = wrap_index(heat->noise.wrapS, heat->noise.wrapT);
  environment.heat = {.turns = {heat->turns[0], heat->turns[1], heat->turns[2], heat->turns[3]},
                      .rise = heat->rise,
                      .drift = heat->drift,
                      .glow = heat->glow,
                      .cut = heat->cut};
}

extern "C" int fhVkSceneWaterBounds(const void* key, float* low, float* high) {
  const auto it = sScene.blocks.find(key);
  if (it == sScene.blocks.end() || !it->second[FH_VK_WATER].floor) {
    return 0;
  }
  std::ranges::copy(it->second[FH_VK_WATER].floor->low, low);
  std::ranges::copy(it->second[FH_VK_WATER].floor->high, high);
  return 1;
}

extern "C" void fhVkSceneAddBlock(const void* key, uint32_t part, const FhVkTriangles* terrain) {
  struct Vertex {
    std::array<float, 7> values;
    uint32_t color;
    bool operator==(const Vertex&) const = default;
  };
  struct VertexHash {
    size_t operator()(const Vertex& vertex) const { return XXH3_64bits(&vertex, sizeof(vertex)); }
  };
  const Stopwatch watch;
  auto& block = sScene.blocks[key][part];
  block = {};
  if (terrain->surfaceCount == 0) {
    return;
  }
  auto mesh = std::make_shared<Mesh>();
  std::unordered_map<Vertex, uint32_t, VertexHash> unique;
  const float* positions = terrain->positions;
  const bool layered =
      std::ranges::any_of(terrain->surfaces, terrain->surfaces + terrain->surfaceCount,
                          [](const FhVkSurface& surface) { return surface.blend != 0; });
  for (uint32_t i = 0; i < terrain->surfaceCount; ++i) {
    const auto& in = terrain->surfaces[i];
    if (in.triangleCount == 0) {
      continue;
    }
    mesh->parts.push_back({static_cast<uint32_t>(mesh->indices.size()), in.triangleCount * 3, in.alphaTest == 0});
    auto& surface = block.surfaces.emplace_back(
        Surface{.flags = (in.alphaTest != 0 ? SurfaceAlphaTest : 0) | (in.indoor != 0 ? SurfaceIndoor : 0) |
                         (in.fixedColor != 0 ? SurfaceFixedColor : 0) | (in.lamplit != 0 ? SurfaceLamplit : 0) |
                         (in.reflective != 0 ? SurfaceReflective : 0) | (in.clouded != 0 ? SurfaceClouded : 0) | in.lit << SurfaceLitShift |
                         ((in.shaderFlags & HeatedShader) != 0 ? SurfaceHeated : 0),
                .blend = in.blend});
    read_layers(surface, in);
    block.sources.push_back(in);
    if (part == FH_VK_TERRAIN && in.layers[1].texture.data == nullptr) {
      const auto color = find_lava_color(surface.texture);
      if (color[0] > 0.f) {
        surface.flags |= SurfaceLava;
        std::vector<std::array<Point, 3>> triangles(in.triangleCount);
        for (uint32_t i = 0; i < in.triangleCount * 3; ++i) {
          const float* corner = &positions[(in.firstTriangle * 3 + i) * 3];
          triangles[i / 3][i % 3] = {corner[0], corner[1], corner[2]};
        }
        split_lava(triangles, color, 0, block.lava);
      }
    }
    for (const auto& texture : {surface.texture, surface.layerTexture}) {
      if (const auto it = sScene.textures.find(texture); it != sScene.textures.end()) {
        it->second.due = 0;
      }
    }
    for (uint32_t corner = in.firstTriangle * 3; corner < (in.firstTriangle + in.triangleCount) * 3; ++corner) {
      const Vertex vertex{{positions[corner * 3], positions[corner * 3 + 1], positions[corner * 3 + 2],
                           terrain->uvs[0][corner * 2], terrain->uvs[0][corner * 2 + 1],
                           layered ? terrain->uvs[1][corner * 2] : 0.f, layered ? terrain->uvs[1][corner * 2 + 1] : 0.f},
                          terrain->colors[corner]};
      if (in.reflective != 0 || part == FH_VK_WATER) {
        auto& floor = block.floor ? *block.floor : block.floor.emplace();
        for (size_t axis = 0; axis < 3; ++axis) {
          floor.low[axis] = std::min(floor.low[axis], vertex.values[axis]);
          floor.high[axis] = std::max(floor.high[axis], vertex.values[axis]);
        }
      }
      const auto [it, inserted] = unique.try_emplace(vertex, static_cast<uint32_t>(mesh->positions.size()));
      if (inserted) {
        mesh->positions.push_back({vertex.values[0], vertex.values[1], vertex.values[2]});
        mesh->uvs.push_back({vertex.values[3], vertex.values[4]});
        mesh->colors.push_back(vertex.color);
        if (layered) {
          mesh->layerUvs.push_back({vertex.values[5], vertex.values[6]});
        }
      }
      mesh->indices.push_back(it->second);
    }
  }
  mesh->hash = hash_mesh(*mesh);
  block.mesh = std::move(mesh);
  sScene.captureMs += watch.ms();
}

extern "C" void fhVkSceneAddInstance(const void* key, float x, float y, float z) {
  const auto it = sScene.blocks.find(key);
  if (it == sScene.blocks.end() || !sScene.scene) {
    return;
  }
  const bool water = sScene.scene->environment.waves.data != nullptr;
  for (size_t part = 0; part < it->second.size(); ++part) {
    const auto& block = it->second[part];
    if (!block.mesh || block.mesh->indices.empty() || (part == FH_VK_SHEET && !sScene.shading) ||
        (part == FH_VK_WATER && !water)) {
      continue;
    }
    sScene.scene->instances.push_back({.mesh = block.mesh,
                                       .surfaces = block.surfaces,
                                       .transform = {{{1.f, 0.f, 0.f, x}, {0.f, 1.f, 0.f, y}, {0.f, 0.f, 1.f, z}}},
                                       .mask = PartMasks[part]});
    auto& surfaces = sScene.scene->instances.back().surfaces;
    for (size_t i = 0; i < surfaces.size(); ++i) {
      auto& surface = surfaces[i];
      if (sScene.enclosed) {
        surface.flags |= SurfaceIndoor;
      }
      if (block.sources[i].animated != nullptr && sScene.animate != nullptr) {
        FhVkSurface layers{.blend = surface.blend};
        sScene.animate(block.sources[i].animated, &layers);
        read_layers(surface, layers);
      }
      if ((surface.flags & SurfaceFixedColor) == 0) {
        surface.ambient = sScene.terrainColor;
      }
      if (sScene.shading && sScene.light != nullptr) {
        surface.lighting = light_terrain(block.sources[i], {x, y, z});
      }
    }
    for (auto patch : block.lava) {
      patch.place.corner = {patch.place.corner[0] + x, patch.place.corner[1] + y, patch.place.corner[2] + z};
      sScene.scene->lava.push_back(patch);
    }
    if (block.floor) {
      auto& floor = sScene.floors.emplace_back(*block.floor);
      const std::array offset{x, y, z};
      for (size_t axis = 0; axis < 3; ++axis) {
        floor.low[axis] += offset[axis];
        floor.high[axis] += offset[axis];
      }
    }
  }
}

extern "C" void fhVkSceneInvalidateBlock(const void* block) { sScene.blocks.erase(block); }

extern "C" void fhVkSceneStoreLight(const void* texture) {
  if (sScene.enabled && sScene.shading) {
    aurora::gx::store_light_texture(texture);
    sScene.lastShade.reset();
  }
}

extern "C" void fhVkSceneStoreShine(const void* texture) {
  if (sScene.enabled && sScene.shading) {
    aurora::gx::store_shine_texture(texture);
    sScene.lastShade.reset();
  }
}

extern "C" void fhVkSceneFrame(void) {
  if (fhVkCheckFrame()) {
    return;
  }
  if (auto record = take_scene()) {
    submit_frame({.width = 1, .height = 1, .record = std::move(record)});
  }
}
