#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "sky_common.glsl"

layout(set = 0, binding = 5) uniform sampler samplers[9];
layout(set = 0, binding = 6) uniform texture2D textures[];
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 color;
layout(location = 2) in vec3 place;
layout(location = 3) in vec2 fade_uv;
layout(location = 0) out vec4 result;
layout(location = 1) out vec4 depth;

void main() {
  const vec4 texel = texture(sampler2D(textures[params.texture_index], samplers[params.wrap]), uv);
  vec4 lit = clamp(texel * color * vec4(params.color, params.opacity), 0.0, 1.0);
  if (params.fade > 0.0) {
    const float cover = texture(sampler2D(textures[params.texture_index], samplers[params.wrap]), fade_uv).a;
    lit.a *= 1.0 - min(params.fade * cover, 1.0);
  }
  result = vec4(mix(lit.rgb, params.tint.rgb, params.tint.a) * lit.a, lit.a);
  depth = vec4(params.fog * length(place) * lit.a, 0.0, 0.0, lit.a);
}
