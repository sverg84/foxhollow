#extension GL_EXT_ray_query : require
#extension GL_EXT_nonuniform_qualifier : require

#include "shadow_common.glsl"

layout(set = 0, binding = 0) uniform accelerationStructureEXT scene;
layout(set = 0, binding = 5) uniform sampler samplers[9];
layout(set = 0, binding = 6) uniform texture2D textures[];

const uint MASK_TERRAIN = 1;
const uint MASK_OBJECT = 2;
const uint MASK_WATER = 4;
const uint MASK_SHEET = 8;
const uint MASK_SOLID = 16;
const uint MASK_EFFECT = 32;
const uint MASK_GLOW = 64;
const uint MASK_SEEN = MASK_TERRAIN | MASK_OBJECT | MASK_SHEET;
const uint WRAP_SHIFT = 8;
const uint NO_TEXTURE = 0xffffffffu;
const float GOLDEN_ANGLE = 2.3999632;
const uint PATTERN[16] = uint[](8, 9, 5, 11, 0, 7, 3, 14, 10, 12, 4, 6, 13, 1, 2, 15);

vec2 texture_position(Geometry geometry, int triangle, vec2 weights) {
  const vec2 a = geometry.uvs.values[geometry.indices.values[triangle * 3]];
  const vec2 b = geometry.uvs.values[geometry.indices.values[triangle * 3 + 1]];
  const vec2 c = geometry.uvs.values[geometry.indices.values[triangle * 3 + 2]];
  const vec3 uv = vec3(a * (1.0 - weights.x - weights.y) + b * weights.x + c * weights.y, 1.0);
  const float m[6] = geometry.uv_matrix;
  return vec2(dot(vec3(m[0], m[1], m[2]), uv), dot(vec3(m[3], m[4], m[5]), uv));
}

vec4 read_image(uint index, uint wrap, vec2 uv) {
  return textureLod(sampler2D(textures[nonuniformEXT(index)], samplers[nonuniformEXT(wrap & 15u)]), uv, 0.0);
}

vec4 read_texture(Geometry geometry, int triangle, vec2 weights) {
  return read_image(geometry.texture_index, geometry.flags >> WRAP_SHIFT, texture_position(geometry, triangle, weights));
}

bool covered(int first, int part, int triangle, vec2 weights) {
  Geometry geometry = params.geometries.items[first + part];
  if (geometry.texture_index == NO_TEXTURE) {
    return true;
  }
  return floor(read_texture(geometry, triangle, weights).a * 255.0 + 0.5) > float(geometry.alpha_reference);
}

struct Hit {
  float distance;
  uint flags;
};

#define RUN_QUERY(query) \
  while (rayQueryProceedEXT(query)) { \
    if (rayQueryGetIntersectionTypeEXT(query, false) == gl_RayQueryCandidateIntersectionTriangleEXT && \
        covered(rayQueryGetIntersectionInstanceCustomIndexEXT(query, false), \
                rayQueryGetIntersectionGeometryIndexEXT(query, false), \
                rayQueryGetIntersectionPrimitiveIndexEXT(query, false), \
                rayQueryGetIntersectionBarycentricsEXT(query, false))) { \
      rayQueryConfirmIntersectionEXT(query); \
    } \
  }

Hit trace(vec3 origin, vec3 direction, float reach, uint mask, uint ray_flags) {
  rayQueryEXT query;
  rayQueryInitializeEXT(query, scene, ray_flags, mask, origin, 0.0, direction, reach);
  RUN_QUERY(query)
  if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT) {
    return Hit(-1.0, 0u);
  }
  const int index = rayQueryGetIntersectionInstanceCustomIndexEXT(query, true) +
                    rayQueryGetIntersectionGeometryIndexEXT(query, true);
  return Hit(rayQueryGetIntersectionTEXT(query, true), params.geometries.items[index].flags);
}
