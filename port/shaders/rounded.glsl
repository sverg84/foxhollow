#ifndef REFLECTION
layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Normals {
  uint values[];
};

vec3 read_normal(uint packed) {
  return vec3(ivec3(int(packed << 22u), int(packed << 12u), int(packed << 2u)) >> 22);
}
#endif

bool find_rounded(vec3 origin, vec3 normal, float bias, out vec3 rounded) {
  rounded = origin;
  rayQueryEXT query;
  rayQueryInitializeEXT(query, scene, gl_RayFlagsNoneEXT, MASK_OBJECT, origin, 0.0, -normal, bias * 2.0 + 1.0);
  RUN_QUERY(query)
  if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT) {
    return false;
  }
  Geometry geometry =
      params.geometries.items[rayQueryGetIntersectionInstanceCustomIndexEXT(query, true) +
                              rayQueryGetIntersectionGeometryIndexEXT(query, true)];
  if (all(equal(geometry.normals, uvec2(0u)))) {
    return false;
  }
  const int triangle = rayQueryGetIntersectionPrimitiveIndexEXT(query, true);
  const vec2 weights = rayQueryGetIntersectionBarycentricsEXT(query, true);
  const vec3 shares = vec3(1.0 - weights.x - weights.y, weights);
  const mat4x3 placement = rayQueryGetIntersectionObjectToWorldEXT(query, true);
  const vec3 point = origin - normal * rayQueryGetIntersectionTEXT(query, true);
  vec3 lift = vec3(0.0);
  for (int i = 0; i < 3; ++i) {
    const uint corner = geometry.indices.values[triangle * 3 + i];
    const vec3 turned = mat3(placement) * read_normal(Normals(geometry.normals).values[corner]);
    if (dot(turned, turned) > 1e-8) {
      const vec3 outward = normalize(turned);
      const float depth = dot(point - placement * vec4(geometry.positions.values[corner], 1.0), outward);
      lift -= outward * min(depth, 0.0) * shares[i];
    }
  }
  rounded = origin + lift;
  return true;
}
