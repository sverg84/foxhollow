layout(set = 0, binding = 10, rgba16f) uniform image2D light_traced;
layout(set = 0, binding = 11, rgba16f) uniform image2D light_smoothed;
layout(set = 0, binding = 12, rgba16f) uniform RESULT_ACCESS image2D light_result;

const uint LIT_SHIFT = 16;
const uint LIT_ADDED = 0;
const uint LIT_MODULATED = 1;
const uint LIT_BLENDED = 2;
const uint LIT_NONE = 3;
const uint LIT_OBJECT = 4;
const float WEAKEST_LIGHT = 0.002;
const float MODULATED_FLOOR = 0.1;
const float BLENDED_FLOOR = 0.6;
const float OBJECT_FLOOR = 0.3;
const float SHADED_ENERGY = 0.15;
const float ALBEDO_LIMIT = 0.7;
const float ALBEDO_GAIN = 3.0;

float falloff(Light light, float distance) {
  if (distance >= light.range) {
    return 0.0;
  }
  const float ratio = distance / light.range;
  const float window = (1.0 - ratio * ratio) * (1.0 - ratio * ratio);
  return window / max(dot(light.attenuation, vec3(1.0, distance, distance * distance)), 1e-3);
}

float strongest(vec3 color) {
  return max(color.r, max(color.g, color.b));
}

vec3 light_energy(Light light, vec3 position, vec3 normal, bool added) {
  const vec3 offset = light.position - position;
  const float distance = length(offset);
  const float reach = added ? light.reach : 1.0;
  if (distance >= light.range * reach) {
    return vec3(0.0);
  }
  const float facing = clamp((dot(normal, offset / max(distance, 1e-4)) + 0.25) / 1.25, 0.0, 1.0);
  return light.color * falloff(light, distance / reach) * facing;
}
