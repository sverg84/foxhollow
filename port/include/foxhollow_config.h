#ifndef FOXHOLLOW_CONFIG_H_
#define FOXHOLLOW_CONFIG_H_

#include <aurora/aurora.h>
#include <dolphin/types.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  FH_SCREEN_STYLE_AUTO = 0,
  FH_SCREEN_STYLE_NARROW,
  FH_SCREEN_STYLE_WIDE
} FhScreenStyle;

typedef enum {
  FH_SETTING_FULLSCREEN = 0,
  FH_SETTING_SCREEN_STYLE,
  FH_SETTING_RENDER_SCALE,
  FH_SETTING_VSYNC,
  FH_SETTING_FRAME_LIMIT,
  FH_SETTING_RENDERER,
  FH_SETTING_WAIT_FOR_SHADERS,
  FH_SETTING_RT_SHADOWS,
  FH_SETTING_RT_SHADOW_STRENGTH,
  FH_SETTING_RT_HARDWARE,
  FH_SETTING_RT_SUN_SIZE,
  FH_SETTING_RT_AMBIENT,
  FH_SETTING_RT_AMBIENT_RADIUS,
  FH_SETTING_RT_AMBIENT_INTENSITY,
  FH_SETTING_RT_REFLECTIONS,
  FH_SETTING_RT_REFLECTION_INTENSITY,
  FH_SETTING_RT_REFLECTION_FRESNEL,
  FH_SETTING_RT_WATER,
  FH_SETTING_RT_WATER_INTENSITY,
  FH_SETTING_RT_WATER_FRESNEL,
  FH_SETTING_RT_WATER_RIPPLES,
  FH_SETTING_RT_LIGHTS,
  FH_SETTING_RT_EXTRA_LIGHTS,
  FH_SETTING_RT_LIGHT_BRIGHTNESS,
  FH_SETTING_RT_TORCH_RANGE,
  FH_SETTING_RT_TORCH_SIZE,
  FH_SETTING_COUNT
} FhSettingId;

typedef struct {
  const char* section;
  const char* key;
  const char* env;
  const char* const* choices;
  int whole;
  f32 minimum;
  f32 maximum;
  f32 fallback;
} FhSettingInfo;

const FhSettingInfo* fhSettingInfo(FhSettingId id);
f32 fhSettingValue(FhSettingId id);
f32 fhSettingStored(FhSettingId id);
int fhSettingOverridden(FhSettingId id);
void fhSettingChange(FhSettingId id, f32 value);
int fhSettingParse(FhSettingId id, const char* text, f32* out);
void fhSettingFormat(FhSettingId id, f32 value, char* out, size_t capacity);

FhScreenStyle fhConfigScreenStyle(void);
int fhConfigScreenStyleIsForced(void);
int fhConfigScreenStyleIsWide(void);
f32 fhConfigDisplayAspect(void);
int fhConfigFullscreen(void);
int fhConfigVsync(void);
int fhConfigWaitForShaders(void);
int fhConfigFrameLimit(void);
void fhConfigSetFrameLimit(int limit);
f32 fhConfigRenderScale(void);
AuroraBackend fhConfigBackend(void);
int fhConfigRtShadows(void);
f32 fhConfigRtShadowStrength(void);
int fhConfigRtHardware(void);
f32 fhConfigRtSunSize(void);
int fhConfigRtAmbient(void);
f32 fhConfigRtAmbientRadius(void);
f32 fhConfigRtAmbientIntensity(void);
int fhConfigRtReflections(void);
f32 fhConfigRtReflectionIntensity(void);
f32 fhConfigRtReflectionFresnel(void);
int fhConfigRtWater(void);
f32 fhConfigRtWaterIntensity(void);
f32 fhConfigRtWaterFresnel(void);
f32 fhConfigRtWaterRipples(void);
int fhConfigRtLights(void);
f32 fhConfigRtLightBrightness(void);
f32 fhConfigRtTorchRange(void);
f32 fhConfigRtTorchSize(void);
int fhConfigRtExtraLights(void);
int fhConfigRtDebug(void);
void fhConfigSetRt(int shadows, int lights, int extraLights, int debug);
void fhConfigSetRtHardware(int hardware);
void fhConfigSetRtSunSize(f32 size);
void fhConfigSetRtAmbient(int ambient, f32 radius, f32 intensity);
void fhConfigSetRtReflections(int reflections, f32 intensity, f32 fresnel);
void fhConfigSetRtWater(int water, f32 intensity, f32 fresnel, f32 ripples);
void fhConfigSetRtTorchRange(f32 range);
void fhConfigSetRtTorchSize(f32 size);
int fhConfigRevision(void);
int fhConfigLanguage(void);
const char* fhConfigMemoryCardPath(void);
const char* fhConfigAutosavePath(void);
const char* fhConfigUserPath(void);
const char* fhConfigCachePath(void);

#ifdef __cplusplus
}
#endif

#endif /* FOXHOLLOW_CONFIG_H_ */
