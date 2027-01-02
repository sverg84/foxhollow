#extension GL_EXT_buffer_reference_uvec2 : require
#define REFLECTION

#include "trace_common.glsl"

layout(set = 0, binding = 13) uniform samplerCube sky_pictures[2];

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Colors {
  uint values[];
};

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Normals {
  uint values[];
};

struct SurfaceLight {
  vec3 position;
  vec3 direction;
  vec3 color;
  vec3 angle;
  vec3 fade;
};

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Lighting {
  uint kind;
  uint vertex_count;
  uint pixel_count;
  vec3 vertex_material;
  vec3 vertex_ambient;
  vec3 pixel_material;
  vec3 pixel_ambient;
  uint shine_count;
  uint shine_channel;
  uint shine_wrap;
  uint shine_tinted;
  float shine_alpha;
  SurfaceLight lights[];
};

const uint LIGHTING_KIND = 15;
const uint LIGHTING_OBJECT = 0;
const uint LIGHTING_ADDED = 1;
const uint LIGHTING_MODULATED = 2;
const uint LIGHTING_BLENDED = 3;
const uint LIGHTING_TRACED = 4;
const uint LIGHTING_VERTEX_DIFFUSE = 16;
const uint LIGHTING_PIXEL_DIFFUSE = 32;
const uint LIT_SHIFT = 16;
const uint LIT_NONE = 3;
const uint LAVA_RAYS = 4;
const float LAVA_PART_LIMIT = 1.5;
const float LAVA_FLOOR = 0.5;
const float LIGHT_GAP = 3.0;
const float WEAKEST_LIGHT = 0.002;
const float ALBEDO_LIMIT = 0.7;
const float ALBEDO_GAIN = 3.0;
const uint FLAG_ALPHA_TEST = 1;
const uint FLAG_INDOOR = 2;
const uint FLAG_REFLECTIVE = 8;
const uint FLAG_UNREADABLE = 32;
const uint FLAG_CLOUDED = 64;
const uint FLAG_LAMPLIT = 128;
const uint FLAG_HULL = 1 << 19;
const uint FLAG_HEATED = 1 << 21;
const uint LAYER_WRAP_SHIFT = 12;
const uint SWAP_NONE = 0x24;
const uint SWAP_LAYER_SHIFT = 6;
const uint BLEND_ADD = 4;
const uint BLEND_MULTIPLY = 6;
const uint BLEND_GLOW = 8;
const uint BLEND_OVER = 16;
const uint BLEND_LIT = 32;
const float CLOUD_SCALE = 0.0005;
const float CLOUD_LIGHT = 1.5;
const float SKY_CENTER = 0.5;
const float SKY_OFFSET = 6.0;
const float SKY_TURNS = 3.0;
const uint SHADE_LIGHT = 1;
const uint SHADE_SUN = 2;
const uint SHADE_DIRECT = 4;
const float FAR = 1e5;
const float INDOOR_SHADOW_REACH = 200.0;
const float UNREADABLE_COLOR = 0.5;
const int EFFECT_LIMIT = 16;
const float GLOW_REACH = 100.0;

struct Material {
  bool valid;
  float distance;
  uint flags;
  vec3 normal;
  vec3 rounded;
  vec3 color;
#ifdef AUDIT
  vec3 position;
  uint mask;
  bool textured;
  bool layered;
  vec2 uv;
  vec4 tint;
  vec4 base;
  vec3 layer;
#endif
};

#ifdef AUDIT
const Material NO_MATERIAL = Material(false, 0.0, 0u, vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0), 0u, false, false, vec2(0.0),
                                      vec4(1.0), vec4(1.0), vec3(0.0));
#else
const Material NO_MATERIAL = Material(false, 0.0, 0u, vec3(0.0), vec3(0.0), vec3(0.0));
#endif

#ifdef AUDIT
uint find_mask(vec3 origin, vec3 direction, float distance) {
  const float margin = 0.001 + distance * 1e-5;
  for (uint mask = MASK_TERRAIN; mask <= MASK_SHEET; mask <<= 1) {
    if (mask != MASK_WATER) {
      const float hit = trace(origin, direction, distance + margin, mask, gl_RayFlagsNoneEXT).distance;
      if (hit >= 0.0 && abs(hit - distance) <= margin) {
        return mask;
      }
    }
  }
  return 0u;
}
#endif

vec3 read_normal(uint packed) {
  const ivec3 parts = ivec3(int(packed << 22u), int(packed << 12u), int(packed << 2u)) >> 22;
  return vec3(parts) / 511.0;
}

vec3 light_point(Lighting lighting, uint first, uint count, bool diffuse, vec3 position, vec3 normal) {
  vec3 total = vec3(0.0);
  for (uint i = first; i < first + count; ++i) {
    const SurfaceLight light = lighting.lights[i];
    const vec3 offset = light.position - position;
    const float distance = length(offset);
    const vec3 direction = offset / max(distance, 1e-10);
    const float cosine = max(dot(direction, light.direction), 0.0);
    const float fade = dot(light.fade, vec3(1.0, distance, distance * distance));
    const float strength = fade > 1e-8 ? max(dot(light.angle, vec3(1.0, cosine, cosine * cosine)) / fade, 0.0) : 0.0;
    total += light.color * strength * (diffuse ? max(dot(direction, normal), 0.0) : 1.0);
  }
  return total;
}

const float BALL_CELL = 2.0 / 15.0;
const float BALL_DEPTH = -2.0;

struct Ball {
  vec2 seen;
  mat3 positions;
  mat3 normals;
  vec3 shares;
};

Ball find_ball(vec3 normal, mat3 viewer) {
  Ball ball;
  ball.seen = (normal * viewer).xy;
  const vec2 at = (clamp(ball.seen, vec2(-1.0), vec2(1.0)) + 1.0) / BALL_CELL;
  const vec2 cell = min(floor(at), vec2(15.0));
  const vec2 part = at - cell;
  const bool far = part.x + part.y > 1.0;
  const vec2 corners[3] = vec2[](far ? vec2(1.0) : vec2(0.0), vec2(1.0, 0.0), vec2(0.0, 1.0));
  ball.shares = far ? vec3(part.x + part.y - 1.0, 1.0 - part.y, 1.0 - part.x) : vec3(1.0 - part.x - part.y, part);
  for (int i = 0; i < 3; ++i) {
    const vec2 flat_part = (cell + corners[i]) * BALL_CELL - 1.0;
    ball.positions[i] = viewer * vec3(flat_part, BALL_DEPTH);
    ball.normals[i] = normalize(viewer * vec3(flat_part, sqrt(max(1.0 - dot(flat_part, flat_part), 0.0))));
  }
  return ball;
}

vec3 light_object(Lighting lighting, mat3 positions, mat3 normals, vec3 shares, Ball ball) {
  vec3 color = vec3(0.0);
  if (any(greaterThan(lighting.vertex_material, vec3(0.0)))) {
    for (int i = 0; i < 3; ++i) {
      const vec3 light = light_point(lighting, 0u, lighting.vertex_count,
                                     (lighting.kind & LIGHTING_VERTEX_DIFFUSE) != 0u, positions[i], normals[i]);
      color += lighting.vertex_material * min(lighting.vertex_ambient + light, vec3(1.0)) * shares[i];
    }
  }
  if (any(greaterThan(lighting.pixel_material, vec3(0.0)))) {
    for (int i = 0; i < 3; ++i) {
      const vec3 light = light_point(lighting, lighting.vertex_count, lighting.pixel_count,
                                     (lighting.kind & LIGHTING_PIXEL_DIFFUSE) != 0u, ball.positions[i], ball.normals[i]);
      color += lighting.pixel_material * min(lighting.pixel_ambient + light, vec3(1.0)) * ball.shares[i];
    }
  }
  return min(color, vec3(1.0));
}

float light_shine(Lighting lighting, uint image, Ball ball, mat3 viewer) {
  const vec4 base = image == NO_TEXTURE ? vec4(0.0)
                                        : read_image(image, lighting.shine_wrap, vec2(0.5) + vec2(0.5, -0.5) * ball.seen);
  const uint first = lighting.vertex_count + lighting.pixel_count;
  float total = base[lighting.shine_channel];
  for (uint i = first; i < first + lighting.shine_count; ++i) {
    const SurfaceLight light = lighting.lights[i];
    const vec3 direction = normalize(light.position);
    const vec3 middle = normalize(direction + viewer[2]);
    vec2 parts = vec2(0.0);
    for (int corner = 0; corner < 3; ++corner) {
      const float facing = dot(ball.normals[corner], direction);
      if (facing <= 0.0) {
        continue;
      }
      const float gloss = max(dot(ball.normals[corner], middle), 0.0);
      const vec3 powers = vec3(1.0, gloss, gloss * gloss);
      const float fade = dot(light.fade, powers);
      const float strength = fade > 1e-8 ? max(dot(light.angle, powers) / fade, 0.0) : 0.0;
      parts += min(vec2(strength, facing) * light.direction.xy, vec2(1.0)) * ball.shares[corner];
    }
    total += parts.x * parts.y;
  }
  return min(min(total, 1.0) + base.g * lighting.shine_alpha, 1.0);
}

vec3 light_traced(Lighting lighting, vec3 position, vec3 normal, vec3 color) {
  vec3 total = vec3(0.0);
  const vec3 origin = position + normal * 0.25;
  for (uint i = 0; i < lighting.pixel_count; ++i) {
    const SurfaceLight light = lighting.lights[i];
    const vec3 offset = light.position - position;
    const float distance = length(offset);
    const float ratio = distance / (light.angle.x * light.angle.y);
    if (ratio >= 1.0) {
      continue;
    }
    const float along = distance / light.angle.y;
    const float window = (1.0 - ratio * ratio) * (1.0 - ratio * ratio);
    const float facing = clamp((dot(normal, offset / max(distance, 1e-4)) + 0.25) / 1.25, 0.0, 1.0);
    const vec3 energy = light.color * window * facing / max(dot(light.fade, vec3(1.0, along, along * along)), 1e-3);
    if (max(energy.r, max(energy.g, energy.b)) < WEAKEST_LIGHT) {
      continue;
    }
    const vec3 path = light.position - origin;
    const float reach = length(path);
    const float limit = reach - min(LIGHT_GAP, reach * 0.25);
    if (trace(origin, path / max(reach, 1e-4), limit, MASK_TERRAIN, gl_RayFlagsTerminateOnFirstHitEXT).distance < 0.0) {
      total += energy;
    }
  }
  return color + total * color * min(ALBEDO_LIMIT / max(max(color.r, max(color.g, color.b)), 1e-3), ALBEDO_GAIN);
}

vec3 light_terrain(Lighting lighting, vec3 position, vec3 normal, vec3 color, float share) {
  const uint kind = lighting.kind & LIGHTING_KIND;
  if (kind == LIGHTING_TRACED) {
    return light_traced(lighting, position, normal, color);
  }
  vec3 total = vec3(0.0);
  for (uint i = 0; i < lighting.pixel_count; ++i) {
    const SurfaceLight light = lighting.lights[i];
    const vec4 offset = vec4((position - light.position) / max(light.angle.x, 0.1), 0.0);
    const vec3 seen = offset.x * params.inverse_view[0].xyz + offset.y * params.inverse_view[1].xyz +
                      offset.z * params.inverse_view[2].xyz;
    total += light.color * max(1.0 - length(seen.xz), 0.0) * max(1.0 - abs(seen.y), 0.0);
  }
  total = min(total, vec3(1.0));
  return kind == LIGHTING_MODULATED ? color * total
         : kind == LIGHTING_BLENDED ? mix(min(color + total, vec3(1.0)), color * total, share)
                                    : color + total;
}

vec3 swap_color(vec4 color, uint swaps) {
  const uint order = (swaps & 63u) ^ SWAP_NONE;
  return order == SWAP_NONE ? color.rgb : vec3(color[order & 3u], color[order >> 2 & 3u], color[order >> 4 & 3u]);
}

vec2 heat_noise(vec2 uv) {
  return floor(read_image(params.environment.noise, params.environment.noise_wrap, uv).ar * 255.0 + 0.5) - 128.0;
}

vec3 heat_color(vec3 color, float red, vec2 uv) {
  const mat2 tilt = mat2(0.70710678, 0.70710678, -0.70710678, 0.70710678);
  const vec4 turns = params.environment.heat_turns;
  const vec2 first = heat_noise(uv * 0.9 + vec2(0.0, params.environment.heat_rise));
  const vec2 second = heat_noise(tilt * uv * 1.2 + params.environment.heat_drift);
  const vec2 moved = mat2(turns.x, -turns.y, turns.y, turns.x) * first + mat2(turns.z, -turns.w, turns.w, turns.z) * second;
  const vec2 size = vec2(textureSize(
      sampler2D(textures[nonuniformEXT(params.environment.haze)], samplers[nonuniformEXT(params.environment.haze_wrap)]), 0));
  const vec3 haze = read_image(params.environment.haze, params.environment.haze_wrap, uv + moved / size).rgb;
  return mix(min(color + vec3(params.environment.heat_glow, 0.0, 0.0), vec3(1.0)), haze,
             clamp((red - params.environment.heat_cut) * 4.0, 0.0, 1.0));
}

Material trace_masked(uint mask, vec3 origin, vec3 direction, float near, float far, bool colored, mat3 viewer) {
  Material material = NO_MATERIAL;
  rayQueryEXT query;
  rayQueryInitializeEXT(query, scene, gl_RayFlagsNoneEXT, mask, origin, near, direction, far);
  RUN_QUERY(query)
  if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT) {
    return material;
  }
  Geometry geometry =
      params.geometries.items[rayQueryGetIntersectionInstanceCustomIndexEXT(query, true) +
                              rayQueryGetIntersectionGeometryIndexEXT(query, true)];
  material.valid = true;
  material.distance = rayQueryGetIntersectionTEXT(query, true);
  material.flags = geometry.flags;
  if (!colored && (geometry.flags & (FLAG_REFLECTIVE | FLAG_HULL)) == 0u) {
    return material;
  }
  const int triangle = rayQueryGetIntersectionPrimitiveIndexEXT(query, true);
  const uvec3 corners = uvec3(geometry.indices.values[triangle * 3], geometry.indices.values[triangle * 3 + 1],
                              geometry.indices.values[triangle * 3 + 2]);
  const vec3 a = geometry.positions.values[corners.x];
  const vec3 face = cross(geometry.positions.values[corners.y] - a, geometry.positions.values[corners.z] - a);
  const vec3 normal = face * mat3(rayQueryGetIntersectionWorldToObjectEXT(query, true));
  material.normal = normalize(faceforward(normal, direction, normal));
  material.rounded = material.normal;
  const vec2 weights = rayQueryGetIntersectionBarycentricsEXT(query, true);
  if (!colored) {
    if ((geometry.flags & FLAG_HULL) != 0u && any(notEqual(geometry.normals, uvec2(0u)))) {
      Normals normals = Normals(geometry.normals);
      const vec3 smoothed = read_normal(normals.values[corners.x]) * (1.0 - weights.x - weights.y) +
                            read_normal(normals.values[corners.y]) * weights.x +
                            read_normal(normals.values[corners.z]) * weights.y;
      const vec3 turned = mat3(rayQueryGetIntersectionObjectToWorldEXT(query, true)) * smoothed;
      material.rounded = dot(turned, turned) > 1e-8 ? normalize(turned) : material.normal;
    }
    return material;
  }
  const vec3 shares = vec3(1.0 - weights.x - weights.y, weights);
  const bool lighted = (params.shading & SHADE_LIGHT) != 0u;
  vec4 tint = vec4(1.0);
  if (any(notEqual(geometry.colors, uvec2(0u)))) {
    Colors colors = Colors(geometry.colors);
    tint = unpackUnorm4x8(colors.values[corners.x]) * shares.x + unpackUnorm4x8(colors.values[corners.y]) * shares.y +
           unpackUnorm4x8(colors.values[corners.z]) * shares.z;
  }
  const bool complex = lighted && any(notEqual(geometry.lighting, uvec2(0u)));
  Lighting lighting = Lighting(geometry.lighting);
  const bool object = complex && (lighting.kind & LIGHTING_KIND) == LIGHTING_OBJECT;
  vec3 light = lighted ? tint.rgb * ((geometry.flags & FLAG_LAMPLIT) != 0u ? mix(geometry.ambient, vec3(1.0), tint.a)
                                                                           : geometry.ambient)
                       : vec3(1.0);
  float shine = 0.0;
  if (object) {
    const mat4x3 placement = rayQueryGetIntersectionObjectToWorldEXT(query, true);
    mat3 positions = mat3(material.normal, material.normal, material.normal);
    mat3 normals = positions;
    vec3 lengths = vec3(1.0);
    const bool smooth_normals = any(notEqual(geometry.normals, uvec2(0u)));
    for (int i = 0; i < 3; ++i) {
      positions[i] = placement * vec4(geometry.positions.values[corners[i]], 1.0);
      if (smooth_normals) {
        const uint stored = Normals(geometry.normals).values[corners[i]];
        if (stored != 0u) {
          const vec3 kept = read_normal(stored);
          normals[i] = normalize(mat3(placement) * kept);
          lengths[i] = min(length(kept), 1.0);
        }
      }
    }
    const Ball ball = find_ball(normals * (shares * lengths), viewer);
    light = tint.rgb * light_object(lighting, positions, normals, shares, ball);
    if (geometry.shine_texture != NO_TEXTURE || lighting.shine_count != 0u) {
      shine = light_shine(lighting, geometry.shine_texture, ball, viewer);
    }
  }
  vec4 base = vec4(vec3((geometry.flags & FLAG_UNREADABLE) != 0u ? UNREADABLE_COLOR : 1.0), 1.0);
  if (geometry.texture_index != NO_TEXTURE) {
    base = read_texture(geometry, triangle, weights);
  }
  const vec3 paint = swap_color(base, geometry.swaps);
  const bool heated = (geometry.flags & FLAG_HEATED) != 0u && params.environment.haze != NO_TEXTURE &&
                      params.environment.noise != NO_TEXTURE;
  const bool layered = !heated && geometry.layer_texture != NO_TEXTURE && any(notEqual(geometry.layer_uvs, uvec2(0u)));
  const uint blend = geometry.blend & ~BLEND_LIT;
  vec3 layer = vec3(0.0);
  vec3 shown_layer = vec3(0.0);
  vec3 surface = paint;
  if (layered) {
    Coordinates uvs = Coordinates(geometry.layer_uvs);
    const vec2 uv = uvs.values[corners.x] * shares.x + uvs.values[corners.y] * shares.y +
                    uvs.values[corners.z] * shares.z + geometry.layer_scroll;
    const vec4 above = read_image(geometry.layer_texture, geometry.flags >> LAYER_WRAP_SHIFT, uv);
    layer = above.rgb;
    shown_layer = swap_color(above, geometry.swaps >> SWAP_LAYER_SHIFT);
    if ((geometry.blend & BLEND_LIT) != 0u) {
      surface = blend == BLEND_ADD        ? min(paint + shown_layer, vec3(1.0))
                : blend == BLEND_MULTIPLY ? paint * shown_layer
                                          : mix(shown_layer, paint, base.a);
    }
  }
  material.color = surface * light;
  if (heated) {
    const vec2 start = geometry.uvs.values[corners.x] * shares.x + geometry.uvs.values[corners.y] * shares.y +
                       geometry.uvs.values[corners.z] * shares.z;
    material.color = heat_color(material.color, base.r, start);
  }
  if (shine > 0.0) {
    material.color += shine * light * (lighting.shine_tinted != 0u ? paint : vec3(1.0));
  }
#ifdef AUDIT
  const vec3 local = a * shares.x + geometry.positions.values[corners.y] * shares.y +
                     geometry.positions.values[corners.z] * shares.z;
  material.position = rayQueryGetIntersectionObjectToWorldEXT(query, true) * vec4(local, 1.0);
  material.mask = find_mask(origin, direction, material.distance);
  material.textured = geometry.texture_index != NO_TEXTURE;
  material.uv = texture_position(geometry, triangle, weights);
  material.tint = tint;
  material.base = base;
#endif
#ifdef AUDIT
  material.layered = layered;
  material.layer = layer;
#endif
  if (layered && (geometry.blend & BLEND_LIT) == 0u) {
    material.color = blend == BLEND_ADD        ? material.color + shown_layer
                     : blend == BLEND_MULTIPLY ? material.color * shown_layer
                     : blend == BLEND_OVER     ? mix(shown_layer, material.color, base.a)
                                               : mix(shown_layer, paint, base.a * tint.a) * light;
  }
  if (lighted && (geometry.flags & FLAG_CLOUDED) != 0u && params.environment.clouds != NO_TEXTURE) {
    const vec3 position = origin + direction * material.distance;
    material.color *= CLOUD_LIGHT - read_image(params.environment.clouds, params.environment.cloud_wrap,
                                               position.xz * CLOUD_SCALE + params.environment.cloud_offset).a;
  }
  material.color = min(material.color, vec3(1.0));
  if (geometry.tint != 0u) {
    const vec4 flash = unpackUnorm4x8(geometry.tint);
    material.color = mix(material.color, flash.rgb, flash.a);
  }
  if (complex && !object) {
    material.color = min(light_terrain(lighting, origin + direction * material.distance, material.normal, material.color,
                                       tint.a), vec3(1.0));
  }
  return material;
}

Material trace_material(vec3 origin, vec3 direction, float near, float far, bool colored, mat3 viewer) {
  return trace_masked(MASK_SEEN, origin, direction, near, far, colored, viewer);
}

float fog(float distance) {
  return 1.0 - exp2(-8.0 * clamp((distance - params.fog_start) * params.fog_scale, 0.0, 1.0));
}

float sky_height(vec3 direction, mat3 viewer) {
  const vec3 seen = direction * viewer;
  const float across = seen.y / max(-seen.z, 1e-4) * params.projection.z - params.projection.w;
  const float level = clamp(-viewer[2].y, -1.0, 1.0);
  const float upright = viewer[1].y / max(sqrt(1.0 - level * level), 1e-4);
  return degrees(asin(level) + across * clamp(upright, -1.0, 1.0) * atan(1.0 / params.projection.z)) / 180.0;
}

vec4 trace_sky(vec3 direction, mat3 viewer) {
  if (params.environment.gradient == NO_TEXTURE) {
    return vec4(0.0);
  }
  const float height = float(textureSize(sampler2D(textures[nonuniformEXT(params.environment.gradient)], samplers[0]), 0).y);
  const float along = SKY_CENTER - SKY_OFFSET / height + SKY_TURNS * sky_height(direction, viewer);
  const vec4 tint = params.environment.tint;
  vec3 color = mix(read_image(params.environment.gradient, 0u, vec2(0.5, along)).rgb, tint.rgb, tint.a);
  if (params.environment.layer_count != 0u) {
    vec4 clouds = textureLod(sky_pictures[0], direction, 0.0);
    const float distance = textureLod(sky_pictures[1], direction, 0.0).r / max(clouds.a, 1e-3);
    const float amount = fog(distance * dot(direction, -viewer[2]));
    clouds.rgb = mix(clouds.rgb, unpackUnorm4x8(params.fog_color).rgb * clouds.a, amount);
    color = color * (1.0 - clouds.a) + clouds.rgb;
  }
  return vec4(color, 1.0);
}

float sun_shade(vec3 position, Material material) {
  if ((params.shading & SHADE_SUN) == 0u || params.shadow_strength <= 0.0) {
    return 1.0;
  }
  const bool indoor = (material.flags & FLAG_INDOOR) != 0u;
  const float distance = trace(position, params.sun, indoor ? INDOOR_SHADOW_REACH : FAR,
                               indoor ? MASK_OBJECT : MASK_TERRAIN | MASK_OBJECT,
                               gl_RayFlagsTerminateOnFirstHitEXT).distance;
  return distance >= 0.0 ? 1.0 - params.shadow_strength : 1.0;
}

float reflection_fog(float path, float seen, float depth) {
  return fog(depth * (1.0 + path / seen));
}

float water_fog(float path, float seen, float depth) {
  return 1.0 - min((1.0 - reflection_fog(path, seen, depth)) / max(1.0 - fog(depth), 1e-4), 1.0);
}

mat3 camera_frame() {
  return transpose(mat3(params.inverse_view[0].xyz, params.inverse_view[1].xyz, params.inverse_view[2].xyz));
}

Material find_floor(vec3 eye, vec3 direction, float seen, float z) {
  const float margin = 2.0 * surface_bias(z);
  return trace_material(eye, direction, max(seen - margin, 0.0), seen + margin, false, mat3(1.0));
}

vec3 blend_effect(vec3 color, vec4 effect) {
  return effect.a < 0.0 ? min(color - effect.rgb * effect.a, vec3(1.0)) : mix(color, effect.rgb, effect.a);
}

vec4 blend_effects(vec4 color, vec3 point, vec3 direction, float near, float far, float seen, float depth, float base) {
  float distances[EFFECT_LIMIT];
  vec4 effects[EFFECT_LIMIT];
  int count = 0;
  vec3 total = color.rgb * color.a;
  rayQueryEXT query;
  rayQueryInitializeEXT(query, scene, gl_RayFlagsNoOpaqueEXT, MASK_EFFECT, point, near, direction,
                        far + GLOW_REACH);
  while (rayQueryProceedEXT(query)) {
    if (rayQueryGetIntersectionTypeEXT(query, false) != gl_RayQueryCandidateIntersectionTriangleEXT) {
      continue;
    }
    Geometry geometry =
        params.geometries.items[rayQueryGetIntersectionInstanceCustomIndexEXT(query, false) +
                                rayQueryGetIntersectionGeometryIndexEXT(query, false)];
    const float distance = rayQueryGetIntersectionTEXT(query, false);
    const bool glow = geometry.blend == BLEND_GLOW;
    const float clearance = glow ? clamp(1.0 + (far - distance) / geometry.ambient.x, 0.0, 1.0) : 1.0;
    if ((geometry.flags & FLAG_UNREADABLE) != 0u || clearance <= 0.0 || (!glow && distance >= far)) {
      continue;
    }
    const int triangle = rayQueryGetIntersectionPrimitiveIndexEXT(query, false);
    const vec2 weights = rayQueryGetIntersectionBarycentricsEXT(query, false);
    const vec3 shares = vec3(1.0 - weights.x - weights.y, weights);
    Colors colors = Colors(geometry.colors);
    vec4 effect = vec4(0.0);
    for (int i = 0; i < 3; ++i) {
      effect += unpackUnorm4x8(colors.values[geometry.indices.values[triangle * 3 + i]]) * shares[i];
    }
    if (geometry.texture_index != NO_TEXTURE) {
      const vec4 texel = read_texture(geometry, triangle, weights);
      effect *= glow ? vec4(vec3(1.0), texel.a) : texel;
    }
    effect.a *= clearance;
    if (effect.a <= 0.0 ||
        ((geometry.flags & FLAG_ALPHA_TEST) != 0u &&
         floor(effect.a * 255.0 + 0.5) <= float(geometry.alpha_reference))) {
      continue;
    }
    const float amount = 1.0 - min((1.0 - fog(depth * (1.0 + distance / seen))) / max(1.0 - base, 1e-4), 1.0);
    effect.rgb = mix(effect.rgb, unpackUnorm4x8(params.fog_color).rgb, amount);
    effect.a = geometry.blend == BLEND_ADD || glow ? -effect.a : effect.a;
    int place = count;
    if (count == EFFECT_LIMIT) {
      if (distance >= distances[EFFECT_LIMIT - 1]) {
        total = blend_effect(total, effect);
        continue;
      }
      total = blend_effect(total, effects[EFFECT_LIMIT - 1]);
      place = EFFECT_LIMIT - 1;
    } else {
      ++count;
    }
    for (; place > 0 && distances[place - 1] > distance; --place) {
      distances[place] = distances[place - 1];
      effects[place] = effects[place - 1];
    }
    distances[place] = distance;
    effects[place] = effect;
  }
  while (count > 0) {
    total = blend_effect(total, effects[--count]);
  }
  const float share = max(color.a, max(total.r, max(total.g, total.b)));
  return vec4(total / max(share, 1e-4), share);
}

#include "rounded.glsl"
#include "lava_light.glsl"

float strongest(vec3 color) {
  return max(color.r, max(color.g, color.b));
}

vec3 light_lava(vec3 point, Material hit) {
  Lights lights = params.environment.lights;
  if ((params.shading & SHADE_LIGHT) == 0u || lights.lava_count == 0u || (hit.flags & FLAG_LAVA) != 0u ||
      (hit.flags >> LIT_SHIFT & 7u) == LIT_NONE) {
    return vec3(0.0);
  }
  const float bias = surface_bias(-hit.distance);
  const vec3 origin = point + hit.normal * bias;
  float groups[GROUPS];
  const float total = sum_lava(lights, origin, hit.normal, groups);
  const float strength = strongest(lights.lava_color) * lights.brightness;
  if (total * strength < WEAKEST_LIGHT) {
    return vec3(0.0);
  }
  const float part = min(find_lava_part(lights, origin, hit.normal, bias, total, groups,
                                        ivec2(gl_GlobalInvocationID.xy), LAVA_RAYS),
                         LAVA_PART_LIMIT);
  const float brightest = strongest(hit.color);
  const vec3 albedo =
      max(hit.color, vec3(brightest * LAVA_FLOOR)) * min(ALBEDO_LIMIT / max(brightest, 1e-3), ALBEDO_GAIN);
  return lights.lava_color * lights.brightness * total * part * albedo;
}

vec3 light_hit(vec3 point, Material hit) {
  return min(hit.color * sun_shade(point + hit.normal * 0.25, hit) + light_lava(point, hit), vec3(1.0));
}

struct Bounce {
  Material hit;
  vec4 color;
  vec3 direction;
  float skip;
};

Bounce trace_bounce(vec3 point, vec3 direction, vec3 normal, float seen) {
  const vec3 bounce = reflect(direction, normal);
  const float skip = (0.01 + seen * 1e-5) / max(dot(bounce, normal), 0.01);
  const mat3 viewer = (mat3(1.0) - 2.0 * outerProduct(normal, normal)) * camera_frame();
  const Material hit = trace_masked(MASK_SEEN | MASK_GLOW, point, bounce, skip, FAR, true, viewer);
  if (!hit.valid) {
    return Bounce(hit, trace_sky(bounce, viewer), bounce, skip);
  }
  return Bounce(hit, vec4(light_hit(point + bounce * hit.distance, hit), 1.0), bounce, skip);
}
