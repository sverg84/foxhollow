#pragma once

#include "foxhollow_vk_buffer.hpp"
#include "foxhollow_vk_probe.hpp"
#include "foxhollow_vk_frame.hpp"
#include "foxhollow_vk_texture.hpp"

#include <array>
#include <memory>
#include <unordered_map>
#include <vector>

namespace foxhollow::vk {

inline constexpr uint32_t MaskTerrain = 1;
inline constexpr uint32_t MaskObject = 2;
inline constexpr uint32_t MaskWater = 4;
inline constexpr uint32_t MaskSheet = 8;
inline constexpr uint32_t MaskSolid = 16;
inline constexpr uint32_t MaskEffect = 32;
inline constexpr uint32_t MaskGlow = 64;
inline constexpr uint32_t SurfaceAlphaTest = 1;
inline constexpr uint32_t SurfaceIndoor = 2;
inline constexpr uint32_t SurfaceCharacter = 4;
inline constexpr uint32_t SurfaceReflective = 8;
inline constexpr uint32_t SurfaceFixedColor = 16;
inline constexpr uint32_t SurfaceUnreadable = 32;
inline constexpr uint32_t SurfaceClouded = 64;
inline constexpr uint32_t SurfaceLamplit = 128;
inline constexpr uint32_t SurfaceWrapShift = 8;
inline constexpr uint32_t SurfaceLayerWrapShift = 12;
inline constexpr uint32_t SurfaceLitShift = 16;
inline constexpr uint32_t SurfaceHull = 1u << 19;
inline constexpr uint32_t SurfaceLava = 1u << 20;
inline constexpr uint32_t SurfaceHeated = 1u << 21;
inline constexpr uint32_t LitNone = 3;
inline constexpr uint32_t LitObject = 4;
inline constexpr uint32_t SwapNone = 0x24;
inline constexpr uint32_t SwapLayerShift = 6;
inline constexpr uint32_t BlendAdd = 4;
inline constexpr uint32_t BlendMultiply = 6;
inline constexpr uint32_t BlendGlow = 8;
inline constexpr uint32_t BlendOver = 16;
inline constexpr uint32_t BlendLit = 32;
inline constexpr uint32_t LightLimit = 64;
inline constexpr uint32_t LavaLimit = 64;

inline constexpr uint32_t NoLighting = UINT32_MAX;
inline constexpr uint32_t LightingVertexDiffuse = 16;
inline constexpr uint32_t LightingPixelDiffuse = 32;

struct LightingHeader {
  uint32_t kind = 0;
  uint32_t vertexCount = 0;
  uint32_t pixelCount = 0;
  std::array<float, 3> vertexMaterial{};
  std::array<float, 3> vertexAmbient{};
  std::array<float, 3> pixelMaterial{};
  std::array<float, 3> pixelAmbient{};
  uint32_t shineCount = 0;
  uint32_t shineChannel = 0;
  uint32_t shineWrap = 0;
  uint32_t shineTinted = 0;
  float shineAlpha = 0.f;
};
static_assert(sizeof(LightingHeader) == 80);

struct SurfaceLight {
  std::array<float, 3> position{};
  std::array<float, 3> direction{};
  std::array<float, 3> color{};
  std::array<float, 3> angle{};
  std::array<float, 3> fade{};
};
static_assert(sizeof(SurfaceLight) == 60);

struct MeshPart {
  uint32_t firstIndex = 0;
  uint32_t indexCount = 0;
  bool opaque = true;
};

struct Mesh {
  uint64_t hash = 0;
  bool dynamic = false;
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 2>> uvs;
  std::vector<std::array<float, 2>> layerUvs;
  std::vector<uint32_t> colors;
  std::vector<uint32_t> normals;
  std::vector<uint32_t> indices;
  std::vector<MeshPart> parts;
};

struct Surface {
  TextureKey texture;
  uint32_t flags = 0;
  uint32_t alphaReference = 0;
  std::array<float, 6> uvMatrix{1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
  std::array<float, 3> ambient{1.f, 1.f, 1.f};
  uint32_t lighting = NoLighting;
  TextureKey layerTexture;
  TextureKey shineTexture;
  uint32_t blend = 0;
  std::array<float, 2> layerScroll{};
  uint32_t swaps = 0;
  uint32_t tint = 0;

  bool operator==(const Surface&) const = default;
};

struct Instance {
  std::shared_ptr<const Mesh> mesh;
  std::vector<Surface> surfaces;
  VkTransformMatrixKHR transform{};
  uint32_t mask = 0;
};

struct SkyVertex {
  std::array<float, 3> position{};
  std::array<float, 2> uv{};
  std::array<float, 2> fadeUv{};
  uint32_t color = 0;
};
static_assert(sizeof(SkyVertex) == 32);

struct SkyLayer {
  TextureKey texture;
  uint32_t wrap = 0;
  bool fog = false;
  float opacity = 1.f;
  std::array<float, 3> color{};
  std::array<float, 4> tint{};
  float fade = 0.f;
  std::vector<SkyVertex> vertices;
};

struct SkyDraw {
  VkDeviceAddress vertices = 0;
  uint32_t count = 0;
  uint32_t texture = 0;
  uint32_t wrap = 0;
  bool fog = false;
  float opacity = 1.f;
  std::array<float, 3> color{};
  std::array<float, 4> tint{};
  float fade = 0.f;
};

struct HeatRecord {
  std::array<float, 4> turns{};
  float rise = 0.f;
  float drift = 0.f;
  float glow = 0.f;
  float cut = 1.f;
};
static_assert(sizeof(HeatRecord) == 32);

struct Environment {
  TextureKey gradient;
  std::array<float, 4> tint{};
  TextureKey clouds;
  uint32_t cloudWrap = 0;
  std::array<float, 2> cloudOffset{};
  std::vector<SkyLayer> layers;
  TextureKey waves;
  std::array<float, 2> waveOffset{};
  float waveStrength = 0.f;
  TextureKey haze;
  TextureKey noise;
  uint32_t hazeWrap = 0;
  uint32_t noiseWrap = 0;
  HeatRecord heat;
};

struct Light {
  std::array<float, 3> position{};
  float range = 0.f;
  std::array<float, 3> color{};
  float reach = 1.f;
  std::array<float, 3> attenuation{};
  float radius = 0.f;
  float clearance = 0.f;
};
static_assert(sizeof(Light) == 52);

struct Lava {
  std::array<float, 3> corner{};
  std::array<float, 3> u{};
  std::array<float, 3> v{};
  float slack = 0.f;
};
static_assert(sizeof(Lava) == 40);

struct LightTable {
  uint32_t count = 0;
  float brightness = 1.f;
  float ambient = 0.f;
  uint32_t lavaCount = 0;
  std::array<Light, LightLimit> lights{};
  std::array<float, 3> lavaColor{};
  std::array<Lava, LavaLimit> lava{};
};

struct LavaPatch {
  Lava place;
  std::array<float, 3> color{};
};

struct Scene {
  std::vector<Instance> instances;
  std::vector<TextureUpload> textures;
  Environment environment;
  LightTable lights;
  std::vector<LavaPatch> lava;
  std::vector<uint32_t> lighting;
  std::vector<Probe> probes;
};

struct GeometryRecord {
  VkDeviceAddress positions = 0;
  VkDeviceAddress uvs = 0;
  VkDeviceAddress indices = 0;
  VkDeviceAddress colors = 0;
  VkDeviceAddress layerUvs = 0;
  VkDeviceAddress normals = 0;
  VkDeviceAddress lighting = 0;
  uint32_t texture = 0;
  uint32_t flags = 0;
  std::array<float, 6> uvMatrix{};
  uint32_t alphaReference = 0;
  std::array<float, 3> ambient{};
  uint32_t layerTexture = 0;
  uint32_t blend = 0;
  std::array<float, 2> layerScroll{};
  uint32_t shineTexture = 0;
  uint32_t swaps = 0;
  uint32_t tint = 0;
  uint32_t pad = 0;
};
static_assert(sizeof(GeometryRecord) == 136);

struct EnvironmentRecord {
  std::array<float, 4> tint{};
  std::array<float, 2> cloudOffset{};
  uint32_t gradient = 0;
  uint32_t clouds = 0;
  uint32_t cloudWrap = 0;
  uint32_t layerCount = 0;
  uint32_t waves = 0;
  float waveStrength = 0.f;
  std::array<float, 2> waveOffset{};
  VkDeviceAddress lights = 0;
  HeatRecord heat;
  uint32_t haze = 0;
  uint32_t noise = 0;
  uint32_t hazeWrap = 0;
  uint32_t noiseWrap = 0;
};
static_assert(sizeof(EnvironmentRecord) == 112);

struct AccelStats {
  uint64_t frames = 0;
  uint64_t staticBuilds = 0;
  uint64_t dynamicBuilds = 0;
  uint64_t failures = 0;
  uint32_t instances = 0;
  uint32_t terrainInstances = 0;
  uint32_t dynamicInstances = 0;
  uint32_t geometries = 0;
  uint32_t alphaGeometries = 0;
  uint32_t triangles = 0;
  uint32_t cached = 0;
  uint32_t textures = 0;
  VkDeviceSize reserved = 0;
  double cpuMs = 0.0;
  double gpuMs = 0.0;
  uint64_t gpuFrames = 0;
};

class SceneBuilder {
public:
  explicit SceneBuilder(const Device& device);
  ~SceneBuilder();
  SceneBuilder(const SceneBuilder&) = delete;
  SceneBuilder& operator=(const SceneBuilder&) = delete;

  bool build(const FrameContext& context, const Scene& scene);
  VkAccelerationStructureKHR top_level(uint32_t slot) const { return m_slots[slot].topLevel; }
  VkDeviceAddress geometry_table(uint32_t slot) const { return m_slots[slot].geometryTable; }
  VkDeviceAddress environment(uint32_t slot) const { return m_slots[slot].environment; }
  VkDeviceAddress lights(uint32_t slot) const { return m_slots[slot].lights; }
  const std::vector<SkyDraw>& sky(uint32_t slot) const { return m_slots[slot].sky; }
  TextureStore& textures() { return m_textures; }
  const AccelStats& stats() const { return m_stats; }

private:
  static constexpr uint32_t QueryCount = 3;

  struct Arena {
    std::optional<Buffer> buffer;
    VkDeviceSize used = 0;
  };

  struct Slot {
    Arena upload;
    Arena storage;
    Arena scratch;
    std::vector<VkAccelerationStructureKHR> structures;
    VkAccelerationStructureKHR topLevel = VK_NULL_HANDLE;
    VkDeviceAddress geometryTable = 0;
    VkDeviceAddress environment = 0;
    VkDeviceAddress lights = 0;
    std::vector<SkyDraw> sky;
    bool timed = false;
  };

  struct StaticMesh {
    BufferRange data;
    BufferRange storage;
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    uint64_t lastUsed = 0;
  };

  struct Build {
    std::vector<VkAccelerationStructureGeometryKHR> geometries;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    VkAccelerationStructureBuildGeometryInfoKHR info{};
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
  };

  bool reserve(Arena& arena, VkDeviceSize size, VkBufferUsageFlags usage, MemoryPlace place) const;
  void describe(Build& build, const Mesh& mesh, VkDeviceAddress data) const;
  VkAccelerationStructureKHR create(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                                    VkAccelerationStructureTypeKHR type) const;
  void run_builds(VkCommandBuffer commands, const Slot& slot, std::vector<Build>& builds) const;
  EnvironmentRecord describe(const Environment& environment, uint32_t layerCount);
  void evict();
  void release(StaticMesh& mesh);
  void read_timer(uint32_t index);

  const Device& m_device;
  BufferPool m_pool;
  std::array<Slot, FrameSlots> m_slots;
  std::unordered_map<uint64_t, StaticMesh> m_static;
  TextureStore m_textures;
  VkQueryPool m_queries = VK_NULL_HANDLE;
  uint64_t m_frame = 0;
  AccelStats m_stats;
};

} // namespace foxhollow::vk
