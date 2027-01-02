const uint FLAG_LAVA = 1 << 20;
const float PI = 3.14159265;
const uint GROUPS = 8;
const uint GROUP_SIZE = LAVA_LIMIT / GROUPS;
const float LAVA_REACH = 1e5;
const float FAR_SHARE = 16.0;
const float SMALLEST_ANGLE = 1e-3;
const float TURN_RAYS = 0.5698403;
const float TURN_BLOCKS = 0.7548777;
const float TURN_PIXELS = 0.618034;

vec3 edge(vec3 a, vec3 b) {
  const float x = dot(a, b);
  const float y = abs(x);
  const float v = (0.8543985 + (0.4965155 + 0.0145206 * y) * y) / (3.4175940 + (4.1616724 + y) * y);
  return cross(a, b) * (x > 0.0 ? v : 0.5 * inversesqrt(max(1.0 - x * x, 1e-7)) - v);
}

float lava_share(Lava lava, vec3 origin, vec3 normal) {
  const vec3 a = lava.corner - origin;
  const vec3 face = cross(lava.u, lava.v);
  const float depth = -dot(a, face);
  if (depth <= 0.0) {
    return 0.0;
  }
  const vec3 middle = a + (lava.u + lava.v) * 0.5;
  const float squared = dot(middle, middle);
  if (squared > (dot(lava.u, lava.u) + dot(lava.v, lava.v)) * FAR_SHARE) {
    return depth * max(dot(middle, normal), 0.0) / (PI * squared * squared);
  }
  const vec3 b = a + lava.u;
  const vec3 c = b + lava.v;
  const vec3 d = a + lava.v;
  if (max(max(dot(a, normal), dot(b, normal)), max(dot(c, normal), dot(d, normal))) <= 0.0) {
    return 0.0;
  }
  const vec3 corners[4] = vec3[](normalize(a), normalize(b), normalize(c), normalize(d));
  const vec3 flow = edge(corners[1], corners[0]) + edge(corners[2], corners[1]) + edge(corners[3], corners[2]) +
                    edge(corners[0], corners[3]);
  const float size = length(flow);
  return max((size * size + dot(flow, normal)) / (size + 1.0), 0.0);
}

float turn(vec3 a, vec3 b) {
  return acos(clamp(-dot(a, b), -1.0, 1.0));
}

vec3 aim(Lava lava, vec3 origin, vec2 point, out float angle) {
  const vec2 size = vec2(length(lava.u), length(lava.v));
  const vec3 x = lava.u / size.x;
  const vec3 y = lava.v / size.y;
  const vec3 z = cross(x, y);
  const vec3 from = lava.corner - origin;
  const vec2 low = vec2(dot(from, x), dot(from, y));
  const vec2 high = low + size;
  const float depth = dot(from, z);
  const vec3 a = vec3(low, depth);
  const vec3 b = vec3(high.x, low.y, depth);
  const vec3 c = vec3(high, depth);
  const vec3 d = vec3(low.x, high.y, depth);
  const vec3 n0 = normalize(cross(a, b));
  const vec3 n1 = normalize(cross(b, c));
  const vec3 n2 = normalize(cross(c, d));
  const vec3 n3 = normalize(cross(d, a));
  const float k = 2.0 * PI - turn(n2, n3) - turn(n3, n0);
  angle = turn(n0, n1) + turn(n1, n2) - k;
  if (angle < SMALLEST_ANGLE) {
    const vec3 to = vec3(mix(low, high, point), depth);
    const float squared = dot(to, to);
    angle = size.x * size.y * -depth / (squared * sqrt(squared));
    return normalize(x * to.x + y * to.y + z * to.z);
  }
  const float au = point.x * angle + k;
  const float fu = (cos(au) * n0.z - n2.z) / sin(au);
  const float cu = clamp(inversesqrt(fu * fu + n0.z * n0.z) * (fu > 0.0 ? 1.0 : -1.0), -1.0, 1.0);
  const float xu = clamp(-(cu * depth) / max(sqrt(1.0 - cu * cu), 1e-7), low.x, high.x);
  const float ring = sqrt(xu * xu + depth * depth);
  const float h0 = low.y / sqrt(ring * ring + low.y * low.y);
  const float h1 = high.y / sqrt(ring * ring + high.y * high.y);
  const float h = mix(h0, h1, point.y);
  const float yv = h * h < 1.0 - 1e-6 ? h * ring / sqrt(1.0 - h * h) : high.y;
  return normalize(x * xu + y * yv + z * depth);
}

bool sees_lava(Lava lava, vec3 origin, vec3 direction, out bool blocked) {
  const vec3 normal = normalize(cross(lava.u, lava.v));
  const float reach = (dot(lava.corner - origin, normal) - lava.slack) / min(dot(direction, normal), -1e-5);
  const Hit hit = trace(origin, direction, min(reach, LAVA_REACH), MASK_TERRAIN | MASK_OBJECT, gl_RayFlagsNoneEXT);
  blocked = hit.distance >= 0.0 && (hit.flags & FLAG_LAVA) == 0u;
  return hit.distance >= 0.0 && (hit.flags & FLAG_LAVA) != 0u &&
         abs(dot(origin + direction * hit.distance - lava.corner, normal)) <= lava.slack;
}

float sum_lava(Lights lights, vec3 origin, vec3 normal, out float groups[GROUPS]) {
  groups = float[](0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
  float total = 0.0;
  for (uint i = 0; i < lights.lava_count; ++i) {
    const float share = lava_share(lights.lava[i], origin, normal);
    groups[i / GROUP_SIZE] += share;
    total += share;
  }
  return total;
}

float find_lava_part(Lights lights, vec3 origin, vec3 normal, float bias, float total, float groups[GROUPS], ivec2 pixel,
                     uint rays) {
  const float cell = float(PATTERN[(pixel.x & 3) + (pixel.y & 3) * 4]);
  const float block = float(PATTERN[(pixel.x >> 2 & 3) + (pixel.y >> 2 & 3) * 4]);
  int curved = -1;
  vec3 rounded = origin;
  float seen = 0.0;
  for (uint i = 0; i < rays; ++i) {
    vec2 point = vec2(fract((cell + (block + 0.5) / 16.0) / 16.0 + float(i) / float(rays)),
                      fract(cell * TURN_PIXELS + block * TURN_BLOCKS + float(i) * TURN_RAYS));
    float wanted = point.x * total;
    uint group = 0;
    for (uint j = 0; j < GROUPS; ++j) {
      if (groups[j] <= 0.0) {
        continue;
      }
      group = j;
      if (wanted < groups[j]) {
        break;
      }
      wanted -= groups[j];
    }
    uint chosen = 0;
    float chosen_share = 0.0;
    for (uint j = group * GROUP_SIZE; j < min((group + 1) * GROUP_SIZE, lights.lava_count); ++j) {
      const float share = lava_share(lights.lava[j], origin, normal);
      if (share <= 0.0) {
        continue;
      }
      wanted -= chosen_share;
      chosen = j;
      chosen_share = share;
      if (wanted < share) {
        break;
      }
    }
    if (chosen_share <= 0.0) {
      continue;
    }
    point.x = clamp(wanted / chosen_share, 0.0, 0.9999);
    const Lava lava = lights.lava[chosen];
    float angle;
    const vec3 direction = aim(lava, origin, point, angle);
    const float facing = dot(direction, normal);
    if (facing <= 0.0) {
      continue;
    }
    bool blocked;
    bool visible = sees_lava(lava, origin, direction, blocked);
    if (blocked) {
      if (curved < 0) {
        curved = find_rounded(origin, normal, bias, rounded) ? 1 : 0;
      }
      if (curved == 1) {
        visible = sees_lava(lava, rounded, direction, blocked);
      }
    }
    seen += visible ? angle * facing / (PI * chosen_share) : 0.0;
  }
  return seen / float(rays);
}
