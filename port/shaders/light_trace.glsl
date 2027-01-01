const uint LIT_SHIFT = 16;
const float LIGHT_GAP = 3.0;

float find_blocker(vec3 origin, vec3 direction, float near, float far, uint mask) {
  rayQueryEXT query;
  rayQueryInitializeEXT(query, scene, gl_RayFlagsTerminateOnFirstHitEXT | BLOCKER_FLAGS, mask, origin, near, direction,
                        far);
  RUN_BLOCKER_QUERY(query)
  return rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT
             ? -1.0
             : rayQueryGetIntersectionTEXT(query, true);
}

float trace_light(vec3 origin, vec3 target, float clearance) {
  const vec3 offset = target - origin;
  const float distance = length(offset);
  const vec3 direction = offset / max(distance, 1e-4);
  const float limit = distance - min(LIGHT_GAP, distance * 0.25);
  const float clear = min(distance - abs(clearance), limit);
  const uint near_light = clearance < 0.0 ? MASK_TERRAIN : MASK_TERRAIN | MASK_SOLID;
  if (clear <= 0.0) {
    return find_blocker(origin, direction, 0.0, limit, near_light);
  }
  const float hit = find_blocker(origin, direction, 0.0, clear, MASK_TERRAIN | MASK_OBJECT);
  return hit < 0.0 && clear < limit ? find_blocker(origin, direction, clear, limit, near_light) : hit;
}
