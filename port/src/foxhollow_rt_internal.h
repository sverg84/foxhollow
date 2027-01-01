#ifndef FOXHOLLOW_RT_INTERNAL_H_
#define FOXHOLLOW_RT_INTERNAL_H_

#include "foxhollow_vk.h"

#include <stdint.h>

struct GameObject;
struct Texture;

void fhRtPlaceProbes(void);
void fhRtCaptureEffects(void);
FhVkTexture fhRtReadTexture(const struct Texture* texture);
void fhRtFindCarriedLights(const struct GameObject* obj, const float* position, float height, uint32_t* carried);

#endif
