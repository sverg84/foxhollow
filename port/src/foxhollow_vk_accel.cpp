#include "foxhollow_vk_accel.hpp"
#include "foxhollow_vk_timing.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <span>

namespace foxhollow::vk {
namespace {
constexpr uint64_t KeepFrames = 600;
constexpr uint64_t EvictInterval = 60;
constexpr VkDeviceSize StructureAlignment = 256;
constexpr VkDeviceSize DataAlignment = 16;
constexpr VkDeviceSize ScratchBatchSize = 32 * 1024 * 1024;
constexpr VkDeviceSize ArenaStep = 1024 * 1024;

constexpr VkDeviceSize align(VkDeviceSize value, VkDeviceSize alignment) {
  return (value + alignment - 1) / alignment * alignment;
}

struct MeshLayout {
  VkDeviceSize uvs = 0;
  VkDeviceSize layerUvs = 0;
  VkDeviceSize indices = 0;
  VkDeviceSize colors = 0;
  VkDeviceSize normals = 0;
  VkDeviceSize size = 0;
};

template <class T>
VkDeviceSize byte_size(const std::vector<T>& data) {
  return data.size() * sizeof(T);
}

MeshLayout mesh_layout(const Mesh& mesh) {
  MeshLayout layout;
  layout.uvs = align(byte_size(mesh.positions), DataAlignment);
  layout.indices = align(layout.uvs + byte_size(mesh.uvs), DataAlignment);
  layout.colors = align(layout.indices + byte_size(mesh.indices), DataAlignment);
  layout.layerUvs = align(layout.colors + byte_size(mesh.colors), DataAlignment);
  layout.normals = align(layout.layerUvs + byte_size(mesh.layerUvs), DataAlignment);
  layout.size = align(layout.normals + byte_size(mesh.normals), DataAlignment);
  return layout;
}

void write_mesh(const Mesh& mesh, std::byte* out) {
  const MeshLayout layout = mesh_layout(mesh);
  std::memcpy(out, mesh.positions.data(), byte_size(mesh.positions));
  std::memcpy(out + layout.uvs, mesh.uvs.data(), byte_size(mesh.uvs));
  std::memcpy(out + layout.indices, mesh.indices.data(), byte_size(mesh.indices));
  if (!mesh.colors.empty()) {
    std::memcpy(out + layout.colors, mesh.colors.data(), byte_size(mesh.colors));
  }
  if (!mesh.layerUvs.empty()) {
    std::memcpy(out + layout.layerUvs, mesh.layerUvs.data(), byte_size(mesh.layerUvs));
  }
  if (!mesh.normals.empty()) {
    std::memcpy(out + layout.normals, mesh.normals.data(), byte_size(mesh.normals));
  }
}

void barrier(const Device& device, VkCommandBuffer commands, VkPipelineStageFlags2 sourceStage,
             VkAccessFlags2 sourceAccess, VkPipelineStageFlags2 targetStage, VkAccessFlags2 targetAccess) {
  const VkMemoryBarrier2 memory{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = sourceStage,
                                .srcAccessMask = sourceAccess,
                                .dstStageMask = targetStage,
                                .dstAccessMask = targetAccess};
  const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &memory};
  device.CmdPipelineBarrier2(commands, &dependency);
}
} // namespace

SceneBuilder::SceneBuilder(const Device& device) : m_device(device), m_pool(device), m_textures(device) {
  const VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                   .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                   .queryCount = FrameSlots * QueryCount};
  if (m_device.CreateQueryPool(m_device.handle, &info, nullptr, &m_queries) != VK_SUCCESS) {
    m_queries = VK_NULL_HANDLE;
  }
}

SceneBuilder::~SceneBuilder() {
  for (auto& slot : m_slots) {
    for (const auto structure : slot.structures) {
      m_device.DestroyAccelerationStructureKHR(m_device.handle, structure, nullptr);
    }
  }
  for (auto& [hash, mesh] : m_static) {
    release(mesh);
  }
  if (m_queries != VK_NULL_HANDLE) {
    m_device.DestroyQueryPool(m_device.handle, m_queries, nullptr);
  }
}

bool SceneBuilder::reserve(Arena& arena, VkDeviceSize size, VkBufferUsageFlags usage, MemoryPlace place) const {
  arena.used = 0;
  if (arena.buffer && arena.buffer->size() >= size) {
    return true;
  }
  arena.buffer.reset();
  arena.buffer = Buffer::create(m_device, align(size + size / 4, ArenaStep) + ArenaStep, usage, place);
  return arena.buffer.has_value();
}

void SceneBuilder::describe(Build& build, const Mesh& mesh, VkDeviceAddress data) const {
  const MeshLayout layout = mesh_layout(mesh);
  std::vector<uint32_t> counts;
  build.geometries.clear();
  build.ranges.clear();
  for (const auto& part : mesh.parts) {
    VkAccelerationStructureGeometryKHR geometry{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                                .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
                                                .flags = static_cast<VkGeometryFlagsKHR>(
                                                    part.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR
                                                                : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR)};
    geometry.geometry.triangles = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                                   .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
                                   .vertexData = {.deviceAddress = data},
                                   .vertexStride = sizeof(mesh.positions[0]),
                                   .maxVertex = static_cast<uint32_t>(mesh.positions.size() - 1),
                                   .indexType = VK_INDEX_TYPE_UINT32,
                                   .indexData = {.deviceAddress = data + layout.indices}};
    build.geometries.push_back(geometry);
    build.ranges.push_back({.primitiveCount = part.indexCount / 3,
                            .primitiveOffset = part.firstIndex * static_cast<uint32_t>(sizeof(uint32_t))});
    counts.push_back(part.indexCount / 3);
  }
  build.info = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                .flags = static_cast<VkBuildAccelerationStructureFlagsKHR>(
                    mesh.dynamic ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
                                 : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR),
                .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                .geometryCount = static_cast<uint32_t>(build.geometries.size()),
                .pGeometries = build.geometries.data()};
  build.sizes = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  m_device.GetAccelerationStructureBuildSizesKHR(m_device.handle, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                 &build.info, counts.data(), &build.sizes);
}

VkAccelerationStructureKHR SceneBuilder::create(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                                                VkAccelerationStructureTypeKHR type) const {
  const VkAccelerationStructureCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
                                                  .buffer = buffer,
                                                  .offset = offset,
                                                  .size = size,
                                                  .type = type};
  VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
  if (const VkResult result = m_device.CreateAccelerationStructureKHR(m_device.handle, &info, nullptr, &structure);
      result != VK_SUCCESS) {
    std::fprintf(stderr, "[vk] vkCreateAccelerationStructureKHR %d\n", result);
    return VK_NULL_HANDLE;
  }
  return structure;
}

void SceneBuilder::run_builds(VkCommandBuffer commands, const Slot& slot, std::vector<Build>& builds) const {
  const VkDeviceSize alignment = std::max<VkDeviceSize>(m_device.scratchAlignment, 1);
  const VkDeviceAddress base = align(slot.scratch.buffer->address(), alignment);
  std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
  std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
  VkDeviceSize used = 0;
  const auto flush = [&] {
    if (infos.empty()) {
      return;
    }
    m_device.CmdBuildAccelerationStructuresKHR(commands, static_cast<uint32_t>(infos.size()), infos.data(),
                                               ranges.data());
    barrier(m_device, commands, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
    infos.clear();
    ranges.clear();
    used = 0;
  };
  for (auto& build : builds) {
    const VkDeviceSize size = align(build.sizes.buildScratchSize, alignment);
    if (used != 0 && used + size > ScratchBatchSize) {
      flush();
    }
    build.info.scratchData.deviceAddress = base + used;
    used += size;
    infos.push_back(build.info);
    ranges.push_back(build.ranges.data());
  }
  flush();
}

void SceneBuilder::release(StaticMesh& mesh) {
  if (mesh.structure != VK_NULL_HANDLE) {
    m_device.DestroyAccelerationStructureKHR(m_device.handle, mesh.structure, nullptr);
  }
  if (mesh.data.buffer != VK_NULL_HANDLE) {
    m_pool.free(mesh.data);
  }
  if (mesh.storage.buffer != VK_NULL_HANDLE) {
    m_pool.free(mesh.storage);
  }
  mesh = {};
}

void SceneBuilder::evict() {
  std::erase_if(m_static, [this](auto& entry) {
    if (entry.second.lastUsed + KeepFrames >= m_frame) {
      return false;
    }
    release(entry.second);
    return true;
  });
}

void SceneBuilder::read_timer(uint32_t index) {
  auto& slot = m_slots[index];
  if (!slot.timed) {
    return;
  }
  slot.timed = false;
  std::array<uint64_t, QueryCount> times{};
  if (m_device.GetQueryPoolResults(m_device.handle, m_queries, index * QueryCount, QueryCount, sizeof(times),
                                   times.data(), sizeof(times[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
    const auto elapsed = [&](size_t query) {
      return static_cast<double>(times[query + 1] - times[query]) * m_device.timestampPeriod / 1e6;
    };
    add_timing(Timing::BottomLevel, elapsed(0));
    add_timing(Timing::TopLevel, elapsed(1));
    m_stats.gpuMs += elapsed(0) + elapsed(1);
    ++m_stats.gpuFrames;
  }
}

EnvironmentRecord SceneBuilder::describe(const Environment& environment, uint32_t layerCount) {
  return {.tint = environment.tint,
                        .cloudOffset = environment.cloudOffset,
                        .gradient = m_textures.index(environment.gradient),
                        .clouds = m_textures.index(environment.clouds),
                        .cloudWrap = environment.cloudWrap,
                        .layerCount = layerCount,
                        .waves = m_textures.index(environment.waves),
                        .waveStrength = environment.waveStrength,
                        .waveOffset = environment.waveOffset,
                        .heat = environment.heat,
                        .haze = m_textures.index(environment.haze),
                        .noise = m_textures.index(environment.noise),
                        .hazeWrap = environment.hazeWrap,
                        .noiseWrap = environment.noiseWrap};
}

bool SceneBuilder::build(const FrameContext& context, const Scene& scene) {
  const auto started = std::chrono::steady_clock::now();
  const VkCommandBuffer commands = context.commands;
  auto& slot = m_slots[context.slot];
  ++m_frame;
  read_timer(context.slot);
  m_textures.upload(context, scene.textures);
  for (const auto structure : slot.structures) {
    m_device.DestroyAccelerationStructureKHR(m_device.handle, structure, nullptr);
  }
  slot.structures.clear();
  slot.topLevel = VK_NULL_HANDLE;
  slot.geometryTable = 0;
  slot.sky.clear();
  if (m_frame % EvictInterval == 0) {
    evict();
  }

  struct Item {
    const Mesh* mesh = nullptr;
    StaticMesh* entry = nullptr;
    VkDeviceSize upload = 0;
    VkDeviceSize storage = 0;
    VkDeviceAddress data = 0;
    VkDeviceAddress address = 0;
  };
  std::vector<Item> items(scene.instances.size());
  std::vector<Item*> pending;
  std::vector<Build> builds;
  const auto fail = [&] {
    ++m_stats.failures;
    for (const Item* item : pending) {
      if (item->entry != nullptr) {
        release(*item->entry);
        m_static.erase(item->mesh->hash);
      }
    }
    return false;
  };

  VkDeviceSize uploadSize = 0;
  uint32_t geometryCount = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    auto& item = items[i];
    item.mesh = scene.instances[i].mesh.get();
    geometryCount += static_cast<uint32_t>(item.mesh->parts.size());
    if (!item.mesh->dynamic) {
      const auto [it, inserted] = m_static.try_emplace(item.mesh->hash);
      item.entry = &it->second;
      item.entry->lastUsed = m_frame;
      if (!inserted) {
        continue;
      }
    }
    item.upload = uploadSize;
    uploadSize += mesh_layout(*item.mesh).size;
    pending.push_back(&item);
  }
  const VkDeviceSize instanceOffset = uploadSize;
  uploadSize = align(uploadSize + items.size() * sizeof(VkAccelerationStructureInstanceKHR), DataAlignment);
  const VkDeviceSize recordOffset = uploadSize;
  uploadSize = align(uploadSize + geometryCount * sizeof(GeometryRecord), DataAlignment);
  const VkDeviceSize environmentOffset = uploadSize;
  uploadSize = align(uploadSize + sizeof(EnvironmentRecord), DataAlignment);
  const VkDeviceSize lightOffset = uploadSize;
  uploadSize = align(uploadSize + sizeof(LightTable), DataAlignment);
  const VkDeviceSize lightingOffset = uploadSize;
  uploadSize = align(uploadSize + byte_size(scene.lighting), DataAlignment);
  const VkDeviceSize skyOffset = uploadSize;
  for (const auto& layer : scene.environment.layers) {
    uploadSize += byte_size(layer.vertices);
  }
  if (!reserve(slot.upload, uploadSize, BuildInputUsage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryPlace::Upload)) {
    return fail();
  }
  auto* upload = static_cast<std::byte*>(slot.upload.buffer->data());

  std::vector<VkBufferCopy> copies;
  std::vector<VkBuffer> copyTargets;
  VkDeviceSize storageSize = 0;
  VkDeviceSize scratchSize = 0;
  VkDeviceSize scratchLargest = 0;
  const VkDeviceSize scratchAlignment = std::max<VkDeviceSize>(m_device.scratchAlignment, 1);
  builds.resize(pending.size());
  for (size_t i = 0; i < pending.size(); ++i) {
    auto& item = *pending[i];
    write_mesh(*item.mesh, upload + item.upload);
    if (item.entry != nullptr) {
      const VkDeviceSize size = mesh_layout(*item.mesh).size;
      const auto data = m_pool.allocate(size);
      if (!data) {
        return fail();
      }
      item.entry->data = *data;
      item.data = data->address;
      copies.push_back({item.upload, data->offset, size});
      copyTargets.push_back(data->buffer);
    } else {
      item.data = slot.upload.buffer->address() + item.upload;
    }
    describe(builds[i], *item.mesh, item.data);
    const auto& sizes = builds[i].sizes;
    if (item.entry != nullptr) {
      const auto storage = m_pool.allocate(sizes.accelerationStructureSize);
      if (!storage) {
        return fail();
      }
      item.entry->storage = *storage;
    } else {
      item.storage = storageSize;
      storageSize += align(sizes.accelerationStructureSize, StructureAlignment);
    }
    const VkDeviceSize scratch = align(sizes.buildScratchSize, scratchAlignment);
    scratchSize += scratch;
    scratchLargest = std::max(scratchLargest, scratch);
  }

  Build top;
  top.geometries.push_back({.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR});
  top.geometries[0].geometry.instances = {.sType =
                                              VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
                                          .data = {.deviceAddress = slot.upload.buffer->address() + instanceOffset}};
  const auto instanceCount = static_cast<uint32_t>(items.size());
  top.ranges.push_back({.primitiveCount = instanceCount});
  top.info = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
              .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
              .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
              .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
              .geometryCount = 1,
              .pGeometries = top.geometries.data()};
  top.sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
  m_device.GetAccelerationStructureBuildSizesKHR(m_device.handle, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                 &top.info, &instanceCount, &top.sizes);
  const VkDeviceSize topOffset = storageSize;
  storageSize += align(top.sizes.accelerationStructureSize, StructureAlignment);
  scratchLargest = std::max(scratchLargest, align(top.sizes.buildScratchSize, scratchAlignment));
  const VkDeviceSize scratchWanted = std::max(scratchLargest, std::min(scratchSize, ScratchBatchSize));
  if (!reserve(slot.storage, storageSize, AccelerationStorageUsage, MemoryPlace::Gpu) ||
      !reserve(slot.scratch, scratchWanted + scratchAlignment, ScratchUsage, MemoryPlace::Gpu)) {
    return fail();
  }

  const auto address_of = [this](VkAccelerationStructureKHR structure) {
    const VkAccelerationStructureDeviceAddressInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = structure};
    return m_device.GetAccelerationStructureDeviceAddressKHR(m_device.handle, &info);
  };
  for (size_t i = 0; i < pending.size(); ++i) {
    auto& item = *pending[i];
    auto& build = builds[i];
    const VkDeviceSize size = build.sizes.accelerationStructureSize;
    VkAccelerationStructureKHR structure;
    if (item.entry != nullptr) {
      structure = create(item.entry->storage.buffer, item.entry->storage.offset, size,
                         VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
      item.entry->structure = structure;
    } else {
      structure = create(slot.storage.buffer->handle(), item.storage, size,
                         VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
      if (structure != VK_NULL_HANDLE) {
        slot.structures.push_back(structure);
      }
    }
    if (structure == VK_NULL_HANDLE) {
      return fail();
    }
    build.info.dstAccelerationStructure = structure;
    item.address = address_of(structure);
    if (item.entry != nullptr) {
      item.entry->address = item.address;
    }
  }
  slot.topLevel = create(slot.storage.buffer->handle(), topOffset, top.sizes.accelerationStructureSize,
                         VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
  if (slot.topLevel == VK_NULL_HANDLE) {
    return fail();
  }
  slot.structures.push_back(slot.topLevel);
  top.info.dstAccelerationStructure = slot.topLevel;

  AccelStats counts;
  auto* instances = reinterpret_cast<VkAccelerationStructureInstanceKHR*>(upload + instanceOffset);
  auto* records = reinterpret_cast<GeometryRecord*>(upload + recordOffset);
  uint32_t firstRecord = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& item = items[i];
    const auto& instance = scene.instances[i];
    const VkDeviceAddress data = item.entry != nullptr ? item.entry->data.address : item.data;
    const MeshLayout layout = mesh_layout(*item.mesh);
    const VkAccelerationStructureInstanceKHR out{
        .transform = instance.transform,
        .instanceCustomIndex = firstRecord,
        .mask = instance.mask,
        .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR,
        .accelerationStructureReference = item.entry != nullptr ? item.entry->address : item.address};
    std::memcpy(&instances[i], &out, sizeof(out));
    for (size_t j = 0; j < item.mesh->parts.size(); ++j) {
      const auto& part = item.mesh->parts[j];
      const auto& surface = instance.surfaces[j];
      const uint32_t texture = m_textures.index(surface.texture);
      const bool unreadable = texture == NoTexture && surface.texture.data != nullptr;
      const GeometryRecord record{.positions = data,
                                  .uvs = data + layout.uvs,
                                  .indices = data + layout.indices + part.firstIndex * sizeof(uint32_t),
                                  .colors = item.mesh->colors.empty() ? 0 : data + layout.colors,
                                  .layerUvs = item.mesh->layerUvs.empty() ? 0 : data + layout.layerUvs,
                                  .normals = item.mesh->normals.empty() ? 0 : data + layout.normals,
                                  .lighting = surface.lighting == NoLighting
                                                  ? 0
                                                  : slot.upload.buffer->address() + lightingOffset +
                                                        surface.lighting * sizeof(uint32_t),
                                  .texture = texture,
                                  .flags = surface.flags | (unreadable ? SurfaceUnreadable : 0),
                                  .uvMatrix = surface.uvMatrix,
                                  .alphaReference = surface.alphaReference,
                                  .ambient = surface.ambient,
                                  .layerTexture = m_textures.index(surface.layerTexture),
                                  .blend = surface.blend,
                                  .layerScroll = surface.layerScroll,
                                  .shineTexture = m_textures.index(surface.shineTexture),
                                  .swaps = surface.swaps,
                                  .tint = surface.tint};
      std::memcpy(&records[firstRecord++], &record, sizeof(record));
      counts.alphaGeometries += part.opaque ? 0 : 1;
    }
    counts.triangles += static_cast<uint32_t>(item.mesh->indices.size() / 3);
    counts.terrainInstances += (instance.mask & MaskTerrain) != 0 ? 1 : 0;
    counts.dynamicInstances += item.mesh->dynamic ? 1 : 0;
  }
  slot.geometryTable = slot.upload.buffer->address() + recordOffset;
  slot.sky.clear();
  VkDeviceSize skyUsed = skyOffset;
  for (const auto& layer : scene.environment.layers) {
    const uint32_t texture = m_textures.index(layer.texture);
    if (texture == NoTexture) {
      continue;
    }
    std::memcpy(upload + skyUsed, layer.vertices.data(), byte_size(layer.vertices));
    slot.sky.push_back({.vertices = slot.upload.buffer->address() + skyUsed,
                        .count = static_cast<uint32_t>(layer.vertices.size()),
                        .texture = texture,
                        .wrap = layer.wrap,
                        .fog = layer.fog,
                        .opacity = layer.opacity,
                        .color = layer.color,
                        .tint = layer.tint,
                        .fade = layer.fade});
    skyUsed += byte_size(layer.vertices);
  }
  EnvironmentRecord environment = describe(scene.environment, static_cast<uint32_t>(slot.sky.size()));
  slot.lights = slot.upload.buffer->address() + lightOffset;
  environment.lights = slot.lights;
  std::memcpy(upload + environmentOffset, &environment, sizeof(environment));
  slot.environment = slot.upload.buffer->address() + environmentOffset;
  std::memcpy(upload + lightOffset, &scene.lights, sizeof(scene.lights));
  if (!scene.lighting.empty()) {
    std::memcpy(upload + lightingOffset, scene.lighting.data(), byte_size(scene.lighting));
  }

  const uint32_t firstQuery = context.slot * QueryCount;
  const auto stamp = [&](uint32_t index) {
    if (m_queries != VK_NULL_HANDLE) {
      m_device.CmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queries, firstQuery + index);
    }
  };
  if (m_queries != VK_NULL_HANDLE) {
    m_device.CmdResetQueryPool(commands, m_queries, firstQuery, QueryCount);
  }
  stamp(0);
  if (!copies.empty()) {
    for (size_t i = 0; i < copies.size(); ++i) {
      m_device.CmdCopyBuffer(commands, slot.upload.buffer->handle(), copyTargets[i], 1, &copies[i]);
    }
    barrier(m_device, commands, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_READ_BIT);
  }
  run_builds(commands, slot, builds);
  stamp(1);
  std::vector<Build> topBuilds;
  topBuilds.push_back(std::move(top));
  topBuilds[0].info.pGeometries = topBuilds[0].geometries.data();
  run_builds(commands, slot, topBuilds);
  barrier(m_device, commands, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
          VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
  stamp(2);
  slot.timed = m_queries != VK_NULL_HANDLE;

  ++m_stats.frames;
  for (const Item* item : pending) {
    ++(item->entry != nullptr ? m_stats.staticBuilds : m_stats.dynamicBuilds);
  }
  m_stats.instances = instanceCount;
  m_stats.terrainInstances = counts.terrainInstances;
  m_stats.dynamicInstances = counts.dynamicInstances;
  m_stats.geometries = geometryCount;
  m_stats.alphaGeometries = counts.alphaGeometries;
  m_stats.triangles = counts.triangles;
  m_stats.cached = static_cast<uint32_t>(m_static.size());
  m_stats.textures = static_cast<uint32_t>(m_textures.count());
  m_stats.reserved = m_pool.reserved() + m_textures.reserved();
  m_stats.cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  return true;
}

} // namespace foxhollow::vk
