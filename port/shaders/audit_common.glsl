#extension GL_EXT_samplerless_texture_functions : require

const uint AUDIT_SHADOW = 0;
const uint AUDIT_AMBIENT = 1;
const uint AUDIT_LIGHTS = 2;
const uint AUDIT_OPEN = 3;
const uint AUDIT_CLOSED = 4;
const uint AUDIT_PRIMARY = 5;
const uint AUDIT_MIRROR = 6;
const uint AUDIT_WATER = 7;

const uint STATE_EMPTY = 0;
const uint STATE_VALID = 1;
const uint STATE_LEFT_OUT = 2;

layout(set = 1, binding = 0, scalar) buffer Audit {
  uint step;
  uint steps;
  uint kind;
  uint stride;
  uint compare;
  uint view;
  uint has_sky;
  uint pad[9];
  vec4 values[];
} audit;
layout(set = 1, binding = 1) uniform texture2D scene_color;
layout(set = 1, binding = 2, r32f) uniform readonly image2D sky_depth;

uint audit_slot(ivec2 pixel, ivec2 size) {
  return uint(pixel.y * size.x + pixel.x) * audit.stride;
}

bool is_sky(ivec2 pixel) {
  const float depth = imageLoad(scene_depth, pixel).x;
  return depth <= 1e-7 || (audit.has_sky != 0u && depth == imageLoad(sky_depth, pixel).x);
}

void check_frozen(ivec2 pixel, uint slot) {
  const vec3 color = texelFetch(scene_color, pixel, 0).rgb;
  const float depth = imageLoad(scene_depth, pixel).x;
  const float packed = float(packUnorm4x8(vec4(color, 0.0)) & 0xffffffu);
  if (audit.step == 0u) {
    audit.values[slot] = vec4(packed, depth, 0.0, 0.0);
  } else if (audit.compare != 0u) {
    if (audit.values[slot].x != packed) {
      audit.values[slot].z += 1.0;
    }
    if (audit.values[slot].y != depth) {
      audit.values[slot].w += 1.0;
    }
  }
}

uvec2 hash_pixel(uvec2 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  v ^= v >> 16u;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  return v ^ (v >> 16u);
}

vec2 audit_sample(ivec2 pixel, uint index, uint stream) {
  const vec2 start = vec2(hash_pixel(uvec2(pixel) + stream * 7919u) >> 8) / 16777216.0;
  return fract(start + float(index) * vec2(0.7548776662, 0.5698402910));
}
