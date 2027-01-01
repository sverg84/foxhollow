#include "foxhollow_config.h"
#include "foxhollow_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FH_ASPECT_NARROW (4.0f / 3.0f)
#define FH_ASPECT_WIDE (16.0f / 9.0f)
#define FH_DEFAULT_FRAME_LIMIT 60

static const char* const sFlagChoices[] = {"0", "1", NULL};
static const char* const sScreenStyleChoices[] = {"auto", "narrow", "wide", NULL};
static const char* const sBackendChoices[] = {"auto",   "d3d11",    "d3d12",  "metal", "vulkan",
                                              "opengl", "opengles", "webgpu", "null",  NULL};
static const AuroraBackend sBackends[] = {BACKEND_AUTO,   BACKEND_D3D11,    BACKEND_D3D12,  BACKEND_METAL, BACKEND_VULKAN,
                                          BACKEND_OPENGL, BACKEND_OPENGLES, BACKEND_WEBGPU, BACKEND_NULL};

#define FH_FLAG(section, key, env, fallback) {section, key, env, sFlagChoices, 1, 0.0f, 1.0f, fallback}
#define FH_NUMBER(section, key, env, minimum, maximum, fallback) {section, key, env, NULL, 0, minimum, maximum, fallback}

static const FhSettingInfo sInfo[FH_SETTING_COUNT] = {
    [FH_SETTING_FULLSCREEN] = FH_FLAG("display", "fullscreen", "FOXHOLLOW_FULLSCREEN", 0.0f),
    [FH_SETTING_SCREEN_STYLE] = {"display", "screen_style", "FOXHOLLOW_SCREEN_STYLE", sScreenStyleChoices, 1, 0.0f, 2.0f,
                                 0.0f},
    [FH_SETTING_RENDER_SCALE] = FH_NUMBER("display", "render_scale", "FOXHOLLOW_RENDER_SCALE", 0.0f, 12.0f, 0.0f),
    [FH_SETTING_VSYNC] = FH_FLAG("display", "vsync", "FOXHOLLOW_VSYNC", 1.0f),
    [FH_SETTING_FRAME_LIMIT] = {"display", "frame_limit", "FOXHOLLOW_FRAME_LIMIT", NULL, 1, 0.0f, 1000.0f,
                                (f32)FH_DEFAULT_FRAME_LIMIT},
    [FH_SETTING_RENDERER] = {"display", "renderer", "FOXHOLLOW_RENDERER", sBackendChoices, 1, 0.0f, 8.0f, 0.0f},
    [FH_SETTING_WAIT_FOR_SHADERS] = FH_FLAG("display", "wait_for_shaders", "FOXHOLLOW_WAIT_FOR_SHADERS", 0.0f),
    [FH_SETTING_RT_SHADOWS] = FH_FLAG("raytracing", "shadows", "FOXHOLLOW_RT_SHADOWS", 0.0f),
    [FH_SETTING_RT_SHADOW_STRENGTH] = FH_NUMBER("raytracing", "shadow_strength", "FOXHOLLOW_RT_SHADOW_STRENGTH", 0.0f, 1.0f,
                                                0.33f),
    [FH_SETTING_RT_HARDWARE] = FH_FLAG("raytracing", "hardware", "FOXHOLLOW_RT_HARDWARE", 1.0f),
    [FH_SETTING_RT_SUN_SIZE] = FH_NUMBER("raytracing", "sun_size", "FOXHOLLOW_RT_SUN_SIZE", 0.0f, 3.0f, 0.5f),
    [FH_SETTING_RT_AMBIENT] = FH_FLAG("raytracing", "ambient_occlusion", "FOXHOLLOW_RT_AO", 0.0f),
    [FH_SETTING_RT_AMBIENT_RADIUS] = FH_NUMBER("raytracing", "ao_radius", "FOXHOLLOW_RT_AO_RADIUS", 5.0f, 200.0f, 40.0f),
    [FH_SETTING_RT_AMBIENT_INTENSITY] = FH_NUMBER("raytracing", "ao_intensity", "FOXHOLLOW_RT_AO_INTENSITY", 0.0f, 3.0f,
                                                  1.0f),
    [FH_SETTING_RT_REFLECTIONS] = FH_FLAG("raytracing", "reflections", "FOXHOLLOW_RT_REFLECTIONS", 0.0f),
    [FH_SETTING_RT_REFLECTION_INTENSITY] = FH_NUMBER("raytracing", "reflection_intensity",
                                                     "FOXHOLLOW_RT_REFLECTION_INTENSITY", 0.0f, 3.0f, 2.0f),
    [FH_SETTING_RT_REFLECTION_FRESNEL] = FH_NUMBER("raytracing", "reflection_fresnel",
                                                   "FOXHOLLOW_RT_REFLECTION_FRESNEL", 0.0f, 1.0f, 0.5f),
    [FH_SETTING_RT_WATER] = FH_FLAG("raytracing", "water", "FOXHOLLOW_RT_WATER", 0.0f),
    [FH_SETTING_RT_WATER_INTENSITY] = FH_NUMBER("raytracing", "water_intensity", "FOXHOLLOW_RT_WATER_INTENSITY", 0.0f,
                                                3.0f, 1.0f),
    [FH_SETTING_RT_WATER_FRESNEL] = FH_NUMBER("raytracing", "water_fresnel", "FOXHOLLOW_RT_WATER_FRESNEL", 0.0f, 1.0f,
                                              1.0f),
    [FH_SETTING_RT_WATER_RIPPLES] = FH_NUMBER("raytracing", "water_ripples", "FOXHOLLOW_RT_WATER_RIPPLES", 0.0f, 3.0f,
                                              1.0f),
    [FH_SETTING_RT_LIGHTS] = FH_FLAG("raytracing", "lights", "FOXHOLLOW_RT_LIGHTS", 0.0f),
    [FH_SETTING_RT_EXTRA_LIGHTS] = FH_FLAG("raytracing", "extra_lights", "FOXHOLLOW_RT_EXTRA_LIGHTS", 0.0f),
    [FH_SETTING_RT_LIGHT_BRIGHTNESS] = FH_NUMBER("raytracing", "light_brightness", "FOXHOLLOW_RT_LIGHT_BRIGHTNESS", 0.0f,
                                                 8.0f, 1.0f),
    [FH_SETTING_RT_TORCH_RANGE] = FH_NUMBER("raytracing", "torch_range", "FOXHOLLOW_RT_TORCH_RANGE", 1.0f, 8.0f, 3.0f),
    [FH_SETTING_RT_TORCH_SIZE] = FH_NUMBER("raytracing", "torch_size", "FOXHOLLOW_RT_TORCH_SIZE", 0.0f, 20.0f, 3.0f),
};

static int sLoaded;
static f32 sValues[FH_SETTING_COUNT];
static f32 sStored[FH_SETTING_COUNT];
static int sOverridden[FH_SETTING_COUNT];
static int sRtDebug;
static int sRevision;
static int sLanguage = -1;
static char sMemoryCardPath[1024];
static int sHasMemoryCardPath;
static char sAutosavePath[1024];
static int sHasAutosavePath;
static char sUserPath[1024];
static int sHasUserPath;
static char sCachePath[1024];
static int sHasCachePath;

int fhSettingParse(FhSettingId id, const char* text, f32* out) {
  const FhSettingInfo* info = &sInfo[id];
  char* end;
  f32 value;

  if (text[0] == '\0') {
    return 0;
  }
  if (info->choices == sFlagChoices) {
    *out = strcmp(text, "0") != 0 && strcmp(text, "false") != 0 && strcmp(text, "off") != 0 && strcmp(text, "no") != 0
               ? 1.0f
               : 0.0f;
    return 1;
  }
  if (info->choices != NULL) {
    int i;
    for (i = 0; info->choices[i] != NULL; i++) {
      if (strcmp(text, info->choices[i]) == 0) {
        *out = (f32)i;
        return 1;
      }
    }
    return 0;
  }
  value = strtof(text, &end);
  if (end == text || *end != '\0' || !(value >= info->minimum && value <= info->maximum)) {
    return 0;
  }
  *out = info->whole ? floorf(value) : value;
  return 1;
}

void fhSettingFormat(FhSettingId id, f32 value, char* out, size_t capacity) {
  const FhSettingInfo* info = &sInfo[id];
  if (info->choices != NULL) {
    snprintf(out, capacity, "%s", info->choices[(int)value]);
  } else {
    snprintf(out, capacity, "%g", value);
  }
}

static int read_path(const char* name, char* out, size_t capacity) {
  const char* value = getenv(name);
  size_t length;
  if (value == NULL || value[0] == '\0') {
    return 0;
  }
  length = strlen(value);
  if (length + 1 >= capacity) {
    return 0;
  }
  memcpy(out, value, length);
  out[length] = '\0';
  return 1;
}

static int parse_language(const char* value) {
  static const char* const codes[] = {"en", "fr", "de", "it", NULL, "es"};
  size_t i;
  if (value == NULL || value[0] == '\0') {
    return -1;
  }
  for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
    if (codes[i] != NULL && strcmp(value, codes[i]) == 0) {
      return (int)i;
    }
  }
  return -1;
}

static void load_settings(void) {
  int i;
  for (i = 0; i < FH_SETTING_COUNT; i++) {
    sStored[i] = sInfo[i].fallback;
  }
  fhSettingsRead(sStored);
  for (i = 0; i < FH_SETTING_COUNT; i++) {
    const char* text = getenv(sInfo[i].env);
    sValues[i] = sStored[i];
    if (text != NULL && text[0] != '\0') {
      sOverridden[i] = 1;
      if (!fhSettingParse((FhSettingId)i, text, &sValues[i])) {
        sValues[i] = sInfo[i].fallback;
      }
    }
  }
}

static void load(void) {
  const char* revision;
  const char* rtDebug;

  if (sLoaded) {
    return;
  }
  sLoaded = 1;

  revision = getenv("FOXHOLLOW_REV");
  if (revision != NULL && revision[0] != '\0') {
    if (strcmp(revision, "0") == 0) {
      sRevision = 0;
    } else if (strcmp(revision, "1") == 0) {
      sRevision = 1;
    } else {
      sRevision = -1;
    }
  }

  sLanguage = parse_language(getenv("FOXHOLLOW_LANGUAGE"));

  sHasMemoryCardPath = read_path("FOXHOLLOW_MEMORY_CARD", sMemoryCardPath, sizeof(sMemoryCardPath));
  sHasAutosavePath = read_path("FOXHOLLOW_AUTOSAVE", sAutosavePath, sizeof(sAutosavePath));
  sHasUserPath = read_path("FOXHOLLOW_USER_DIR", sUserPath, sizeof(sUserPath));
  sHasCachePath = read_path("FOXHOLLOW_CACHE_DIR", sCachePath, sizeof(sCachePath));

  rtDebug = getenv("FOXHOLLOW_RT_DEBUG");
  if (rtDebug != NULL) {
    sRtDebug = atoi(rtDebug);
  }

  load_settings();
}

const FhSettingInfo* fhSettingInfo(FhSettingId id) { return &sInfo[id]; }

f32 fhSettingValue(FhSettingId id) {
  load();
  return sValues[id];
}

f32 fhSettingStored(FhSettingId id) {
  load();
  return sStored[id];
}

int fhSettingOverridden(FhSettingId id) {
  load();
  return sOverridden[id];
}

void fhSettingChange(FhSettingId id, f32 value) {
  load();
  sValues[id] = value;
  if (!sOverridden[id]) {
    sStored[id] = value;
  }
}

FhScreenStyle fhConfigScreenStyle(void) {
  load();
  return (FhScreenStyle)(int)sValues[FH_SETTING_SCREEN_STYLE];
}

int fhConfigScreenStyleIsForced(void) { return fhConfigScreenStyle() != FH_SCREEN_STYLE_AUTO; }

int fhConfigScreenStyleIsWide(void) { return fhConfigScreenStyle() == FH_SCREEN_STYLE_WIDE; }

f32 fhConfigDisplayAspect(void) {
  switch (fhConfigScreenStyle()) {
  case FH_SCREEN_STYLE_WIDE:
    return FH_ASPECT_WIDE;
  case FH_SCREEN_STYLE_NARROW:
    return FH_ASPECT_NARROW;
  default:
    return FH_ASPECT_NARROW;
  }
}

int fhConfigFullscreen(void) {
  load();
  return (int)sValues[FH_SETTING_FULLSCREEN];
}

int fhConfigVsync(void) {
  load();
  return (int)sValues[FH_SETTING_VSYNC];
}

int fhConfigWaitForShaders(void) {
  load();
  return (int)sValues[FH_SETTING_WAIT_FOR_SHADERS];
}

int fhConfigFrameLimit(void) {
  load();
  return (int)sValues[FH_SETTING_FRAME_LIMIT];
}

void fhConfigSetFrameLimit(int limit) {
  load();
  sValues[FH_SETTING_FRAME_LIMIT] = (f32)limit;
}

int fhHighFrameRateTiming(void) {
  load();
  return sValues[FH_SETTING_FRAME_LIMIT] == 0.0f || sValues[FH_SETTING_FRAME_LIMIT] > (f32)FH_DEFAULT_FRAME_LIMIT;
}

f32 fhConfigRenderScale(void) {
  load();
  return sValues[FH_SETTING_RENDER_SCALE];
}

AuroraBackend fhConfigBackend(void) {
  load();
  return sBackends[(int)sValues[FH_SETTING_RENDERER]];
}

int fhConfigRtShadows(void) {
  load();
  return (int)sValues[FH_SETTING_RT_SHADOWS];
}

f32 fhConfigRtShadowStrength(void) {
  load();
  return sValues[FH_SETTING_RT_SHADOW_STRENGTH];
}

int fhConfigRtHardware(void) {
  load();
  return (int)sValues[FH_SETTING_RT_HARDWARE];
}

f32 fhConfigRtSunSize(void) {
  load();
  return sValues[FH_SETTING_RT_SUN_SIZE];
}

int fhConfigRtAmbient(void) {
  load();
  return (int)sValues[FH_SETTING_RT_AMBIENT];
}

f32 fhConfigRtAmbientRadius(void) {
  load();
  return sValues[FH_SETTING_RT_AMBIENT_RADIUS];
}

f32 fhConfigRtAmbientIntensity(void) {
  load();
  return sValues[FH_SETTING_RT_AMBIENT_INTENSITY];
}

int fhConfigRtReflections(void) {
  load();
  return (int)sValues[FH_SETTING_RT_REFLECTIONS];
}

f32 fhConfigRtReflectionIntensity(void) {
  load();
  return sValues[FH_SETTING_RT_REFLECTION_INTENSITY];
}

f32 fhConfigRtReflectionFresnel(void) {
  load();
  return sValues[FH_SETTING_RT_REFLECTION_FRESNEL];
}

int fhConfigRtWater(void) {
  load();
  return (int)sValues[FH_SETTING_RT_WATER];
}

f32 fhConfigRtWaterIntensity(void) {
  load();
  return sValues[FH_SETTING_RT_WATER_INTENSITY];
}

f32 fhConfigRtWaterFresnel(void) {
  load();
  return sValues[FH_SETTING_RT_WATER_FRESNEL];
}

f32 fhConfigRtWaterRipples(void) {
  load();
  return sValues[FH_SETTING_RT_WATER_RIPPLES];
}

int fhConfigRtLights(void) {
  load();
  return (int)sValues[FH_SETTING_RT_LIGHTS];
}

f32 fhConfigRtLightBrightness(void) {
  load();
  return sValues[FH_SETTING_RT_LIGHT_BRIGHTNESS];
}

f32 fhConfigRtTorchRange(void) {
  load();
  return sValues[FH_SETTING_RT_TORCH_RANGE];
}

f32 fhConfigRtTorchSize(void) {
  load();
  return sValues[FH_SETTING_RT_TORCH_SIZE];
}

int fhConfigRtExtraLights(void) {
  load();
  return (int)sValues[FH_SETTING_RT_EXTRA_LIGHTS];
}

int fhConfigRtDebug(void) {
  load();
  return sRtDebug;
}

void fhConfigSetRtHardware(int hardware) {
  load();
  sValues[FH_SETTING_RT_HARDWARE] = (f32)hardware;
}

void fhConfigSetRtSunSize(f32 size) {
  load();
  sValues[FH_SETTING_RT_SUN_SIZE] = size;
}

void fhConfigSetRtAmbient(int ambient, f32 radius, f32 intensity) {
  load();
  sValues[FH_SETTING_RT_AMBIENT] = (f32)ambient;
  sValues[FH_SETTING_RT_AMBIENT_RADIUS] = radius;
  sValues[FH_SETTING_RT_AMBIENT_INTENSITY] = intensity;
}

void fhConfigSetRtReflections(int reflections, f32 intensity, f32 fresnel) {
  load();
  sValues[FH_SETTING_RT_REFLECTIONS] = (f32)reflections;
  sValues[FH_SETTING_RT_REFLECTION_INTENSITY] = intensity;
  sValues[FH_SETTING_RT_REFLECTION_FRESNEL] = fresnel;
}

void fhConfigSetRtWater(int water, f32 intensity, f32 fresnel, f32 ripples) {
  load();
  sValues[FH_SETTING_RT_WATER] = (f32)water;
  sValues[FH_SETTING_RT_WATER_INTENSITY] = intensity;
  sValues[FH_SETTING_RT_WATER_FRESNEL] = fresnel;
  sValues[FH_SETTING_RT_WATER_RIPPLES] = ripples;
}

void fhConfigSetRtTorchRange(f32 range) {
  load();
  sValues[FH_SETTING_RT_TORCH_RANGE] = range;
}

void fhConfigSetRtTorchSize(f32 size) {
  load();
  sValues[FH_SETTING_RT_TORCH_SIZE] = size;
}

void fhConfigSetRt(int shadows, int lights, int extraLights, int debug) {
  load();
  sValues[FH_SETTING_RT_SHADOWS] = (f32)shadows;
  sValues[FH_SETTING_RT_LIGHTS] = (f32)lights;
  sValues[FH_SETTING_RT_EXTRA_LIGHTS] = (f32)extraLights;
  sRtDebug = debug;
}

int fhConfigRevision(void) {
  load();
  return sRevision;
}

int fhConfigLanguage(void) {
  load();
  return sLanguage;
}

const char* fhConfigMemoryCardPath(void) {
  load();
  return sHasMemoryCardPath ? sMemoryCardPath : NULL;
}

const char* fhConfigAutosavePath(void) {
  load();
  return sHasAutosavePath ? sAutosavePath : NULL;
}

const char* fhConfigUserPath(void) {
  load();
  return sHasUserPath ? sUserPath : NULL;
}

const char* fhConfigCachePath(void) {
  load();
  return sHasCachePath ? sCachePath : NULL;
}
