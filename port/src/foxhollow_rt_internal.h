#ifndef FOXHOLLOW_RT_INTERNAL_H_
#define FOXHOLLOW_RT_INTERNAL_H_

#include <stdint.h>

struct GameObject;

void fhRtPlaceProbes(void);
void fhRtFindCarriedLights(const struct GameObject* obj, const float* position, float height, uint32_t* carried);

#endif
