#ifndef FOXHOLLOW_VK_H_
#define FOXHOLLOW_VK_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  FH_VK_TERRAIN,
  FH_VK_SHEET,
  FH_VK_WATER,
  FH_VK_PART_COUNT,
};

typedef struct FhVkTexture {
  const void* data;
  uint32_t width;
  uint32_t height;
  uint32_t format;
  uint32_t wrapS;
  uint32_t wrapT;
} FhVkTexture;

typedef struct FhVkLayer {
  FhVkTexture texture;
  float scroll[2];
} FhVkLayer;

typedef struct FhVkSurface {
  uint32_t firstTriangle;
  uint32_t triangleCount;
  FhVkLayer layers[2];
  uint32_t blend;
  int alphaTest;
  int indoor;
  int fixedColor;
  int lamplit;
  int reflective;
  int clouded;
  uint32_t lit;
  uint32_t shaderFlags;
  float low[3];
  float high[3];
  const void* animated;
} FhVkSurface;

enum {
  FH_VK_LIT_OBJECT,
  FH_VK_LIT_ADDED,
  FH_VK_LIT_MODULATED,
  FH_VK_LIT_BLENDED,
  FH_VK_LIT_TRACED,
};

#define FH_VK_SURFACE_LIGHT_LIMIT 8

typedef struct FhVkSurfaceLight {
  float position[3];
  float color[3];
  float attenuation[3];
  float range;
  float reach;
} FhVkSurfaceLight;

typedef struct FhVkSurfaceLights {
  uint32_t kind;
  uint32_t count;
  FhVkSurfaceLight lights[FH_VK_SURFACE_LIGHT_LIMIT];
} FhVkSurfaceLights;

typedef struct FhVkTriangles {
  const float* positions;
  const float* uvs[2];
  const uint32_t* colors;
  const FhVkSurface* surfaces;
  uint32_t surfaceCount;
} FhVkTriangles;

typedef struct FhVkSky {
  FhVkTexture gradient;
  float tint[4];
  FhVkTexture clouds;
  float cloudOffset[2];
} FhVkSky;

typedef struct FhVkWater {
  FhVkTexture waves;
  float scroll[2];
  float strength;
} FhVkWater;

typedef struct FhVkHeat {
  FhVkTexture haze;
  FhVkTexture noise;
  float turns[4];
  float rise;
  float drift;
  float glow;
  float cut;
} FhVkHeat;

typedef struct FhVkLight {
  float position[3];
  float range;
  float color[3];
  float reach;
  float attenuation[3];
  float radius;
  float clearance;
} FhVkLight;

#define FH_VK_PROBE_LIMIT 64

typedef struct FhVkProbe {
  float position[3];
  float height;
  uint32_t skipped[2];
  uint32_t id;
  float share;
} FhVkProbe;

void fhVkInit(void);
void fhVkShutdown(void);
int fhVkReady(void);

void fhVkCheckSet(int enabled);
int fhVkCheckFailed(void);
int fhVkCheckFrame(void);

void fhVkSceneSet(int enabled);
void fhVkSceneUse(int wanted);
int fhVkSceneFailed(void);
int fhVkSceneActive(void);
int fhVkSceneForced(void);
void fhVkSceneBegin(const float* view, const float* projection, int shading, int normals,
                    int enclosed);
void fhVkSceneEnd(void);
void fhVkSceneMarkCharacter(const void* positions);
void fhVkSceneMarkHull(const void* positions);
void fhVkSceneMarkRoom(const void* positions);
int fhVkSceneContains(const void* positions);
void fhVkSceneMarkLamp(const void* positions);
void fhVkSceneMarkGlow(const void* positions);
void fhVkSceneHidden(int enabled);
void fhVkSceneCountHidden(void);
int fhVkSceneBeginEffects(void);
void fhVkSceneAddGlow(const FhVkTexture* texture, const float* position, float radius, const float* color);
void fhVkSceneEndEffects(void);
int fhVkSceneHasBlock(const void* block);
int fhVkSceneFloors(float* low, float* high);
void fhVkSceneSetTerrainColor(float red, float green, float blue);
void fhVkSceneAddBlock(const void* block, uint32_t part, const FhVkTriangles* terrain);
int fhVkSceneWaterBounds(const void* block, float* low, float* high);
void fhVkSceneSetWater(const FhVkWater* water);
void fhVkSceneSetHeat(const FhVkHeat* heat);
void fhVkSceneAnimate(void (*animate)(const void* source, FhVkSurface* surface));
void fhVkSceneLightTerrain(void (*light)(const FhVkSurface* surface, const float* offset, FhVkSurfaceLights* out));
int fhVkSceneLava(void);
void fhVkSceneSetLights(const FhVkLight* lights, uint32_t count, float brightness);
void fhVkSceneSetProbes(const FhVkProbe* probes, uint32_t count);
int fhVkProbeResult(uint32_t id, float* share);
void fhVkSceneBeginSky(void);
void fhVkSceneEndSky(const float* view);
void fhVkSceneSetSky(const FhVkSky* sky);
void fhVkSceneAddInstance(const void* block, float x, float y, float z);
void fhVkSceneInvalidateBlock(const void* block);
void fhVkSceneStoreLight(const void* texture);
void fhVkSceneStoreShine(const void* texture);
void fhVkSceneFrame(void);

#ifdef __cplusplus
}
#endif

#endif
