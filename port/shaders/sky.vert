#version 460
#extension GL_GOOGLE_include_directive : require

#include "sky_common.glsl"

const float NEAR = 1.0;

layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 color;
layout(location = 2) out vec3 place;
layout(location = 3) out vec2 fade_uv;

vec3 turn(vec3 p, uint face) {
  switch (face) {
  case 0:
    return vec3(-p.z, -p.y, p.x);
  case 1:
    return vec3(p.z, -p.y, -p.x);
  case 2:
    return vec3(p.x, p.z, p.y);
  case 3:
    return vec3(p.x, -p.z, -p.y);
  case 4:
    return vec3(p.x, -p.y, p.z);
  default:
    return vec3(-p.x, -p.y, -p.z);
  }
}

void main() {
  const SkyVertex vertex = params.vertices.items[gl_VertexIndex];
  const vec3 position = turn(vertex.position, params.face);
  gl_Position = vec4(position.xy, NEAR, position.z);
  uv = vertex.uv;
  fade_uv = vertex.fade_uv;
  place = vertex.position;
  color = unpackUnorm4x8(vertex.color);
}
