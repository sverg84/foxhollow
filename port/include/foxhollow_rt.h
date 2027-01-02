#ifndef FOXHOLLOW_RT_H_
#define FOXHOLLOW_RT_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FhRtView {
  float view[3][4];
  float projection[4][4];
  float fogColor[3];
  float fogStart;
  float fogEnd;
} FhRtView;

void fhRtSetSunDirection(float x, float y, float z, float elevation);
void fhRtSetEnclosed(int enclosed);
int fhRtEnclosed(void);
void fhRtRenderSceneShadows(void);
void fhRtBeginSky(void);
void fhRtSetSkyTint(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);
struct Texture;
void fhRtSetSkyGradient(const struct Texture* texture);
void fhRtEndSky(const struct Texture* clouds, float cloudOffsetX, float cloudOffsetZ);
void fhRtBeginTerrain(void);
void fhRtEndTerrain(void);
void fhRtBeginObjects(void);
void fhRtEndObjects(void);
void fhRtRenderSceneLights(void);
struct GameObject;
void fhRtBeginHiddenObjects(void);
void fhRtHideObject(struct GameObject* obj);
enum {
  FH_RT_DRAW_ALL,
  FH_RT_DRAW_HULL,
  FH_RT_DRAW_CHILDREN,
  FH_RT_DRAW_SOLID,
  FH_RT_DRAW_BLENDED
};
void fhRtSetDrawPart(int part);
int fhRtDrawPart(void);
void fhRtMarkObject(const struct GameObject* obj);
int fhRtDrawsEarly(const struct GameObject* obj);
int fhRtDrawsSolid(const struct GameObject* obj);
int fhRtGlows(const struct GameObject* obj);
int fhRtHasBlendedPart(const struct GameObject* obj);
void fhRtAddHull(const struct GameObject* obj);
int fhRtHullInView(void);
int fhRtIsTraced(const struct GameObject* obj);
void fhRtRecordDrawn(const struct GameObject* obj, int drawn);
void fhRtObjectDrawn(const struct GameObject* obj, int drawn);
void fhRtCaptureHiddenObjects(void);
int fhRtReflectsObject(const struct GameObject* obj);
int fhRtReflectsSphere(float x, float y, float z, float radius);
float fhRtNativeShadowScale(const struct GameObject* obj);
float fhRtLightShare(const struct GameObject* obj);
int fhRtReplacesTerrainLights(uint32_t shaderFlags);
int fhRtReplacesReflection(uint32_t shaderFlags);
void fhRtMarkReflection(uint32_t shaderFlags);
int fhRtReflectionsDrawn(void);
int fhRtWaterDrawn(void);
int fhRtLoadWater(int map);
int fhRtGatherLights(void);
void fhRtMarkLamp(const struct GameObject* obj);
int fhRtLightReachesView(float x, float y, float z, float radius);
float fhRtObjectRadius(const struct GameObject* obj);
int fhRtSweepReachesView(float x, float y, float z, float radius, const float* sun, float length);
int fhRtTerrainUsesAllLights(void);
void fhRtSetExtraLight(void* owner, float x, float y, float z, const float* color, float intensity, float range);
void fhRtReleaseExtraLight(void* owner);
float fhRtFlicker(const void* owner);
struct ModelLightStruct;
int fhRtIsLit(const struct ModelLightStruct* light);

void fhRtUpdateToggles(void);
void fhRtCaptureSky(void);
float fhRtShadowStrength(int outdoors);
float fhRtSunPresence(void);
void fhRtSunDirection(float* out);
int fhRtHardware(void);
int fhRtShadows(void);
int fhRtLights(void);
int fhRtAmbient(void);
int fhRtReflections(void);
int fhRtWater(void);
void fhRtSetSunShadowScale(float scale);
float fhRtSunShadowScale(void);
void fhRtSetLightsDrawn(int drawn);
void fhRtDrawMasks(const FhRtView* view, int outdoors, int shadows, int lights);

#ifdef __cplusplus
}
#endif

#endif
