#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Coordinates {
  vec2 values[];
};
layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Indices {
  uint values[];
};

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Positions {
  vec3 values[];
};

struct Geometry {
  Positions positions;
  Coordinates uvs;
  Indices indices;
  uvec2 colors;
  uvec2 layer_uvs;
  uvec2 normals;
  uvec2 lighting;
  uint texture_index;
  uint flags;
  float uv_matrix[6];
  uint alpha_reference;
  vec3 ambient;
  uint layer_texture;
  uint blend;
  vec2 layer_scroll;
  uint shine_texture;
  uint swaps;
  uint tint;
  uint pad;
};

layout(buffer_reference, scalar, buffer_reference_align = 16) readonly buffer Geometries {
  Geometry items[];
};

struct Light {
  vec3 position;
  float range;
  vec3 color;
  float reach;
  vec3 attenuation;
  float radius;
  float clearance;
};

struct Lava {
  vec3 corner;
  vec3 u;
  vec3 v;
  float slack;
};

const uint LAVA_LIMIT = 64;

layout(buffer_reference, scalar, buffer_reference_align = 16) readonly buffer Lights {
  uint count;
  float brightness;
  float ambient;
  uint lava_count;
  Light items[64];
  vec3 lava_color;
  Lava lava[LAVA_LIMIT];
};

#ifdef REFLECTION
layout(buffer_reference, scalar, buffer_reference_align = 16) readonly buffer Environment {
  vec4 tint;
  vec2 cloud_offset;
  uint gradient;
  uint clouds;
  uint cloud_wrap;
  uint layer_count;
  uint waves;
  float wave_strength;
  vec2 wave_offset;
  Lights lights;
  vec4 heat_turns;
  float heat_rise;
  float heat_drift;
  float heat_glow;
  float heat_cut;
  uint haze;
  uint noise;
  uint haze_wrap;
  uint noise_wrap;
};
#endif

layout(push_constant, scalar) uniform Params {
  vec4 inverse_view[3];
  vec4 projection;
  vec2 depth;
  Geometries geometries;
  vec3 sun;
#ifdef REFLECTION
  float shadow_strength;
  uint fog_color;
  float fog_start;
  float fog_scale;
  float intensity;
  float fresnel;
  uint shading;
  Environment environment;
#else
  float sun_size;
  uint rays;
  uint filtered;
  float base_shade;
  float radius;
  Lights lights;
  uvec2 probes;
#endif
} params;

#ifndef RESULT_ACCESS
#define RESULT_ACCESS writeonly
#endif

layout(set = 0, binding = 1, r32f) uniform readonly image2D scene_depth;
layout(set = 0, binding = 2, rgba16f) uniform image2D traced;
layout(set = 0, binding = 3, rg16f) uniform image2D smoothed;
layout(set = 0, binding = 4, r8) uniform RESULT_ACCESS image2D results[2];

struct Surface {
  bool valid;
  vec3 position;
  vec3 normal;
  float bias;
};

vec3 view_ray(ivec2 pixel, ivec2 size) {
  const vec2 ndc = (vec2(pixel) + 0.5) / vec2(size) * vec2(2.0, -2.0) + vec2(-1.0, 1.0);
  return vec3((ndc + params.projection.yw) / params.projection.xz, -1.0);
}

vec4 view_position(ivec2 pixel, ivec2 size) {
  const float depth = imageLoad(scene_depth, clamp(pixel, ivec2(0), size - 1)).x;
  if (depth <= 1e-7) {
    return vec4(0.0);
  }
  const float distance = params.depth.y / (params.depth.x - depth);
  return vec4(view_ray(pixel, size) * distance, 1.0);
}

vec3 tangent(vec3 center, vec4 before, vec4 after) {
  const vec3 a = center - before.xyz;
  const vec3 b = after.xyz - center;
  return before.w > 0.0 && (after.w == 0.0 || abs(a.z) < abs(b.z)) ? a : b;
}

float surface_bias(float z) {
  return 0.25 - z * 0.001;
}

Surface read_surface(ivec2 pixel, ivec2 size) {
  Surface surface;
  const vec4 center = view_position(pixel, size);
  surface.valid = center.w > 0.0;
  surface.position = center.xyz;
  surface.normal = vec3(0.0, 0.0, 1.0);
  surface.bias = surface_bias(center.z);
  if (!surface.valid) {
    return surface;
  }
  const vec3 dx = tangent(center.xyz, view_position(pixel - ivec2(1, 0), size), view_position(pixel + ivec2(1, 0), size));
  const vec3 dy = tangent(center.xyz, view_position(pixel - ivec2(0, 1), size), view_position(pixel + ivec2(0, 1), size));
  const vec3 normal = cross(dy, dx);
  const float length_squared = dot(normal, normal);
  surface.normal = length_squared > 1e-20 ? normal * inversesqrt(length_squared) : -normalize(center.xyz);
  if (dot(surface.normal, center.xyz) > 0.0) {
    surface.normal = -surface.normal;
  }
  return surface;
}

vec3 to_scene(vec4 position) {
  return vec3(dot(params.inverse_view[0], position), dot(params.inverse_view[1], position),
              dot(params.inverse_view[2], position));
}

vec2 pack_normal(vec3 n) {
  n /= abs(n.x) + abs(n.y) + abs(n.z);
  return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(n.xy, vec2(0.0)));
}

vec3 unpack_normal(vec2 e) {
  vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
  const float t = max(-n.z, 0.0);
  n.xy += mix(vec2(t), vec2(-t), greaterThanEqual(n.xy, vec2(0.0)));
  return normalize(n);
}
