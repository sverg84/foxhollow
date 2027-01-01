#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require

struct SkyVertex {
  vec3 position;
  vec2 uv;
  vec2 fade_uv;
  uint color;
};

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer SkyVertices {
  SkyVertex items[];
};

layout(push_constant, scalar) uniform Params {
  SkyVertices vertices;
  uint texture_index;
  uint wrap;
  uint face;
  float opacity;
  vec3 color;
  vec4 tint;
  float fade;
  float fog;
} params;
