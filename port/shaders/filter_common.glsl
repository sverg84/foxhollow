const float SMOOTH_WEIGHTS[5] = float[](0.5, 1.0, 1.0, 1.0, 0.5);
const int FINISH_POINTS = 12;
const float FINISH_ANGLE = 2.3999632;
const float SPREAD_SHARE = 0.15;
const float RADIUS_LIMIT = 12.0;

bool same_surface(ivec2 at, ivec2 size, vec3 center, vec3 normal, float reach) {
  const vec4 near = view_position(at, size);
  return near.w > 0.0 && abs(dot(near.xyz - center, normal)) <= reach &&
         dot(unpack_normal(imageLoad(traced, at).zw), normal) >= 0.8;
}

ivec2 finish_point(int index, float radius, ivec2 pixel, ivec2 size) {
  const float ring = radius * sqrt((float(index) + 0.5) / float(FINISH_POINTS));
  const float angle = float(index) * FINISH_ANGLE;
  return clamp(pixel + ivec2(round(vec2(cos(angle), sin(angle)) * ring)), ivec2(0), size - 1);
}
