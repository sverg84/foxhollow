#include "foxhollow_audit.h"
#include "foxhollow_compat.h"
#include "foxhollow_config.h"
#include "foxhollow_quit.h"
#include "foxhollow_rt.h"
#include "foxhollow_test.h"
#include "foxhollow_settings.h"
#include "foxhollow_vk.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dolphin/types.h>
#include <dolphin/vi.h>

#include "game/objects/object.h"
#include "main/asset_load.h"
#include "main/camera.h"
#include "main/camera_interface.h"
#include "main/dll/savegame.h"
#include "main/dll/savegame_load.h"
#include "main/gamebits.h"
#include "main/map_load.h"
#include "main/mldf_fileid.h"
#include "main/model_light.h"
#include "main/obj_list.h"
#include "main/objanim_internal.h"
#include "main/pi_data_file.h"
#include "main/pi_dolphin.h"
#include "main/rcp_dolphin.h"
#include "main/shader.h"
#include "main/sky_state.h"

void sfaSrand(u32 seed);

#define FH_TEST_MARKER "foxhollow-test-copy.txt"
#define FH_TEST_SPOT_LIMIT 32
#define FH_TEST_MODE_LIMIT 16
#define FH_TEST_SAMPLE_LIMIT 65536
#define FH_TEST_NAME_SIZE 48
#define FH_TEST_LIST_SIZE 128
#define FH_TEST_SLOT_SIZE 0x6ec
#define FH_TEST_SLOT_USED_OFFSET 0x21
#define FH_TEST_LIGHT_LIMIT 50
#define FH_TEST_NEARBY_RANGE 2500.0f
#define FH_TEST_LOAD_TIMEOUT 120.0
#define FH_TEST_MODE_WARMUP 1.5
#define FH_TEST_STEADY_RATE 60.0
#define FH_TEST_SEED 1
#define FH_TEST_RATE_WARMUP 0.5
#define FH_TEST_LEG_LIMIT 16
#define FH_TEST_PRESS_LIMIT 8
#define FH_TEST_LANDED_ARWING 283
#define FH_TEST_WORLD_MAP 466
#define FH_TEST_BIT_LIMIT 4
#define FH_TEST_FRAME_LIMIT 600
#define FH_TEST_STICK_LIMIT 100.0f
#define FH_TEST_RESIZE_FRAMES 7
#define FH_TEST_FULLSCREEN_FRAMES 150

extern u8 gWarpRequested;
extern s16 gArrivedWarpIndex;
GameObject* getArwing(void);
void landed_arwing_runTargetSequence(GameObject* obj);
extern u8* gSkyState;
extern ModelLightStruct* gModelLightList[FH_TEST_LIGHT_LIMIT];
extern u8 gModelLightCount;
extern u8 gMinimapEnabled;
GameObject* Obj_GetPlayerObject(void);
void Obj_SetModelColorOverrideRecursive(GameObject* obj, u8 red, u8 green, u8 blue, u8 alpha, u8 enabled);
void warpToMap(int idx, s8 transType);
int loadSaveGame(int slot, void* save);
int trySaveGame(int slot);
void staffShootFireball(GameObject* obj, void* state, f32 unused);

typedef enum FhTestState {
  FH_TEST_LOADING = 0,
  FH_TEST_NEXT_SPOT,
  FH_TEST_WARPING,
  FH_TEST_SETTLING,
  FH_TEST_MODE_WARMING,
  FH_TEST_CAPTURING,
  FH_TEST_CAPPED_WARMING,
  FH_TEST_MEASURE_CAPPED,
  FH_TEST_UNCAPPED_WARMING,
  FH_TEST_MEASURE_UNCAPPED,
  FH_TEST_WALKING,
  FH_TEST_CHECKING,
  FH_TEST_FINISHED
} FhTestState;

typedef struct FhTestLeg {
  f32 stick[2];
  f32 seconds;
} FhTestLeg;

typedef struct FhTestPress {
  int buttons;
  f32 start;
  f32 seconds;
  f32 every;
} FhTestPress;

typedef struct FhTestSpot {
  char name[FH_TEST_NAME_SIZE];
  int warp;
  int hasPosition;
  f32 position[3];
  int hasLayer;
  int layer;
  int hasAngle;
  int angle;
  f32 time;
  int hasCamera;
  f32 camera[5];
  FhTestLeg legs[FH_TEST_LEG_LIMIT];
  int legCount;
  FhTestPress presses[FH_TEST_PRESS_LIMIT];
  int pressCount;
  f32 launchTime;
  f32 frameGap;
  int bits[FH_TEST_BIT_LIMIT][2];
  int bitCount;
  int hasMap;
  int map;
  int hasPair;
  int pair[2];
  f32 shotTime;
  int hasTint;
  f32 tint[4];
  f32 area[4];
  char modes[FH_TEST_LIST_SIZE];
} FhTestSpot;

typedef struct FhTestMode {
  char name[FH_TEST_NAME_SIZE];
  int shadows;
  int lights;
  int extraLights;
  int debug;
  f32 torchRange;
  f32 torchSize;
  f32 sunSize;
  f32 ambientRadius;
  f32 ambientIntensity;
  f32 reflectionIntensity;
  f32 reflectionFresnel;
  f32 waterIntensity;
  f32 waterFresnel;
  f32 waterRipples;
  int ambient;
  int reflections;
  int water;
  int vulkan;
  int hardware;
  int resize;
  int menu;
  int check;
} FhTestMode;

typedef struct FhTestRate {
  double average;
  double low;
  double worstMs;
} FhTestRate;

static int sChecked;
static int sActive;
static int sPlanValid;
static int sSlot;
static double sSettleSeconds = 8.0;
static double sMeasureSeconds = 4.0;
static char sOutput[768];
static FhTestSpot sSpots[FH_TEST_SPOT_LIMIT];
static int sSpotCount;
static FhTestMode sModes[FH_TEST_MODE_LIMIT];
static int sModeCount;

static FhTestState sState;
static int sStateFrames;
static Uint64 sStateStart;
static Uint64 sLastFrame;
static int sSpot = -1;
static int sMode;
static int sFrameLimit;
static FILE* sResults;
static FILE* sDetails;
static FILE* sTrack;
static int sFrame;
static int sFramePending;
static int sShotFired;
static FhTestRate sCappedRate;
static float sSamples[FH_TEST_SAMPLE_LIMIT];
static int sSampleCount;
static int sResizeFrame;
static int sTinted;

static GameObject* find_object(int dll) {
  int start = 0;
  int count = 0;
  GameObject** objects = ObjList_GetObjects(&start, &count);
  int i;
  for (i = 0; objects != NULL && i < count; i++) {
    if (objects[i] != NULL && objects[i]->anim.modelInstance != NULL && objects[i]->anim.modelInstance->dllId == dll) {
      return objects[i];
    }
  }
  return NULL;
}

static GameObject* test_player(void) {
  GameObject* player = Obj_GetPlayerObject();
  if (player == NULL) {
    player = getArwing();
  }
  return player != NULL ? player : find_object(FH_TEST_WORLD_MAP);
}

static void test_fail(const char* reason) {
  fprintf(stderr, "[test] failed: %s\n", reason);
  fflush(stderr);
  sState = FH_TEST_FINISHED;
  fhRequestQuit();
}

static int parse_floats(const char* text, f32* out, int count) {
  int i;
  for (i = 0; i < count; i++) {
    char* end;
    out[i] = strtof(text, &end);
    if (end == text || (i + 1 < count && *end != ',') || (i + 1 == count && *end != '\0')) {
      return 0;
    }
    text = end + 1;
  }
  return 1;
}

static int parse_int(const char* text, int* out) {
  char* end;
  *out = (int)strtol(text, &end, 0);
  return end != text && *end == '\0';
}

static int parse_time(const char* text, f32* out) {
  int hours;
  int minutes;
  if (sscanf(text, "%d:%d", &hours, &minutes) != 2 || hours < 0 || hours > 23 || minutes < 0 || minutes > 59) {
    return 0;
  }
  *out = (f32)(hours * 3600 + minutes * 60);
  return 1;
}

static int valid_name(const char* name) {
  return name != NULL && strlen(name) < FH_TEST_NAME_SIZE &&
         strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == strlen(name);
}

static int parse_walk(const char* text, FhTestSpot* spot) {
  while (spot->legCount < FH_TEST_LEG_LIMIT) {
    FhTestLeg* leg = &spot->legs[spot->legCount];
    int length = 0;
    if (sscanf(text, "%f,%f,%f%n", &leg->stick[0], &leg->stick[1], &leg->seconds, &length) != 3 ||
        !(fabsf(leg->stick[0]) <= FH_TEST_STICK_LIMIT) || !(fabsf(leg->stick[1]) <= FH_TEST_STICK_LIMIT) ||
        !(leg->seconds > 0.0f)) {
      return 0;
    }
    spot->legCount++;
    text += length;
    if (*text == '\0') {
      return 1;
    }
    if (*text++ != '/') {
      return 0;
    }
  }
  return 0;
}

static int parse_press(const char* text, FhTestSpot* spot) {
  char* end;
  f32 times[3] = {0.0f, 0.0f, 0.0f};
  FhTestPress* press;
  if (spot->pressCount == FH_TEST_PRESS_LIMIT) {
    return 0;
  }
  press = &spot->presses[spot->pressCount++];
  press->buttons = (int)strtol(text, &end, 0);
  if (end == text || *end != ',' || (!parse_floats(end + 1, times, 3) && !parse_floats(end + 1, times, 2))) {
    return 0;
  }
  press->start = times[0];
  press->seconds = times[1];
  press->every = times[2];
  return 1;
}

static int parse_bit(const char* text, FhTestSpot* spot) {
  char* end;
  int* bit;
  if (spot->bitCount == FH_TEST_BIT_LIMIT) {
    return 0;
  }
  bit = spot->bits[spot->bitCount++];
  bit[0] = (int)strtol(text, &end, 0);
  return end != text && *end == ',' && parse_int(end + 1, &bit[1]);
}

static int parse_pair(const char* text, FhTestSpot* spot) {
  char* end;
  spot->pair[0] = (int)strtol(text, &end, 0);
  return end != text && *end == ',' && parse_int(end + 1, &spot->pair[1]);
}

static int parse_spot(char** cursor) {
  FhTestSpot* spot = &sSpots[sSpotCount];
  const char* name = SDL_strtok_r(NULL, " \t", cursor);
  char* token;

  if (sSpotCount == FH_TEST_SPOT_LIMIT || !valid_name(name)) {
    return 0;
  }
  memset(spot, 0, sizeof(*spot));
  strcpy(spot->name, name);
  spot->warp = -1;
  spot->time = -1.0f;
  spot->area[2] = 1.0f;
  spot->area[3] = 1.0f;
  while ((token = SDL_strtok_r(NULL, " \t", cursor)) != NULL) {
    char* value = strchr(token, '=');
    int ok = 0;
    if (value == NULL) {
      return 0;
    }
    *value++ = '\0';
    if (strcmp(token, "warp") == 0) {
      ok = parse_int(value, &spot->warp) && spot->warp >= 0;
    } else if (strcmp(token, "pos") == 0) {
      ok = spot->hasPosition = parse_floats(value, spot->position, 3);
    } else if (strcmp(token, "layer") == 0) {
      ok = spot->hasLayer = parse_int(value, &spot->layer);
    } else if (strcmp(token, "angle") == 0) {
      ok = spot->hasAngle = parse_int(value, &spot->angle);
    } else if (strcmp(token, "time") == 0) {
      ok = parse_time(value, &spot->time);
    } else if (strcmp(token, "cam") == 0) {
      ok = spot->hasCamera = parse_floats(value, spot->camera, 5);
    } else if (strcmp(token, "walk") == 0) {
      ok = parse_walk(value, spot);
    } else if (strcmp(token, "press") == 0) {
      ok = parse_press(value, spot);
    } else if (strcmp(token, "bit") == 0) {
      ok = parse_bit(value, spot);
    } else if (strcmp(token, "map") == 0) {
      ok = spot->hasMap = parse_int(value, &spot->map);
    } else if (strcmp(token, "pair") == 0) {
      ok = spot->hasPair = parse_pair(value, spot);
    } else if (strcmp(token, "tint") == 0) {
      ok = spot->hasTint = parse_floats(value, spot->tint, 4);
    } else if (strcmp(token, "modes") == 0) {
      ok = snprintf(spot->modes, sizeof(spot->modes), ",%s,", value) < (int)sizeof(spot->modes);
    } else if (strcmp(token, "area") == 0) {
      ok = parse_floats(value, spot->area, 4) && spot->area[0] < spot->area[2] && spot->area[1] < spot->area[3];
    } else if (strcmp(token, "gap") == 0) {
      ok = parse_floats(value, &spot->frameGap, 1) && spot->frameGap > 0.0f;
    } else if (strcmp(token, "launch") == 0) {
      ok = parse_floats(value, &spot->launchTime, 1) && spot->launchTime > 0.0f;
    } else if (strcmp(token, "shot") == 0) {
      ok = parse_floats(value, &spot->shotTime, 1) && spot->shotTime > 0.0f;
    }
    if (!ok) {
      return 0;
    }
  }
  if (spot->hasPosition && spot->warp < 0) {
    return 0;
  }
  sSpotCount++;
  return 1;
}

static int parse_mode(char** cursor) {
  FhTestMode* mode = &sModes[sModeCount];
  const char* name = SDL_strtok_r(NULL, " \t", cursor);
  char* token;

  if (sModeCount == FH_TEST_MODE_LIMIT || !valid_name(name)) {
    return 0;
  }
  memset(mode, 0, sizeof(*mode));
  mode->torchRange = fhConfigRtTorchRange();
  mode->torchSize = fhConfigRtTorchSize();
  mode->sunSize = fhConfigRtSunSize();
  mode->ambientRadius = fhConfigRtAmbientRadius();
  mode->ambientIntensity = fhConfigRtAmbientIntensity();
  mode->reflectionIntensity = fhConfigRtReflectionIntensity();
  mode->reflectionFresnel = fhConfigRtReflectionFresnel();
  mode->waterIntensity = fhConfigRtWaterIntensity();
  mode->waterFresnel = fhConfigRtWaterFresnel();
  mode->waterRipples = fhConfigRtWaterRipples();
  mode->hardware = fhConfigRtHardware();
  mode->check = FH_AUDIT_NONE;
  strcpy(mode->name, name);
  while ((token = SDL_strtok_r(NULL, " \t", cursor)) != NULL) {
    if (strcmp(token, "shadows") == 0) {
      mode->shadows = 1;
    } else if (strcmp(token, "lights") == 0) {
      mode->lights = 1;
    } else if (strcmp(token, "vulkan") == 0) {
      mode->vulkan = 1;
    } else if (strcmp(token, "hardware") == 0) {
      mode->hardware = 1;
    } else if (strcmp(token, "nohardware") == 0) {
      mode->hardware = 0;
    } else if (strcmp(token, "ao") == 0) {
      mode->ambient = 1;
    } else if (strcmp(token, "reflect") == 0) {
      mode->reflections = 1;
    } else if (strcmp(token, "water") == 0) {
      mode->water = 1;
    } else if (strcmp(token, "resize") == 0) {
      mode->resize = 1;
    } else if (strcmp(token, "menu") == 0) {
      mode->menu = 1;
    } else if (strcmp(token, "extra") == 0) {
      mode->extraLights = 1;
    } else if (strncmp(token, "range=", 6) == 0) {
      if (!parse_floats(token + 6, &mode->torchRange, 1) || !(mode->torchRange >= 1.0f && mode->torchRange <= 8.0f)) {
        return 0;
      }
    } else if (strncmp(token, "sun=", 4) == 0) {
      if (!parse_floats(token + 4, &mode->sunSize, 1) || !(mode->sunSize >= 0.0f && mode->sunSize <= 3.0f)) {
        return 0;
      }
    } else if (strncmp(token, "radius=", 7) == 0) {
      if (!parse_floats(token + 7, &mode->ambientRadius, 1) ||
          !(mode->ambientRadius >= 5.0f && mode->ambientRadius <= 100000.0f)) {
        return 0;
      }
    } else if (strncmp(token, "intensity=", 10) == 0) {
      if (!parse_floats(token + 10, &mode->ambientIntensity, 1) ||
          !(mode->ambientIntensity >= 0.0f && mode->ambientIntensity <= 3.0f)) {
        return 0;
      }
    } else if (strncmp(token, "reflection=", 11) == 0) {
      if (!parse_floats(token + 11, &mode->reflectionIntensity, 1) ||
          !(mode->reflectionIntensity >= 0.0f && mode->reflectionIntensity <= 3.0f)) {
        return 0;
      }
    } else if (strncmp(token, "fresnel=", 8) == 0) {
      if (!parse_floats(token + 8, &mode->reflectionFresnel, 1) ||
          !(mode->reflectionFresnel >= 0.0f && mode->reflectionFresnel <= 1.0f)) {
        return 0;
      }
    } else if (strncmp(token, "water=", 6) == 0) {
      if (!parse_floats(token + 6, &mode->waterIntensity, 1) || !(mode->waterIntensity >= 0.0f && mode->waterIntensity <= 3.0f)) {
        return 0;
      }
    } else if (strncmp(token, "waterfresnel=", 13) == 0) {
      if (!parse_floats(token + 13, &mode->waterFresnel, 1) || !(mode->waterFresnel >= 0.0f && mode->waterFresnel <= 1.0f)) {
        return 0;
      }
    } else if (strncmp(token, "ripples=", 8) == 0) {
      if (!parse_floats(token + 8, &mode->waterRipples, 1) || !(mode->waterRipples >= 0.0f && mode->waterRipples <= 3.0f)) {
        return 0;
      }
    } else if (strncmp(token, "size=", 5) == 0) {
      if (!parse_floats(token + 5, &mode->torchSize, 1) || !(mode->torchSize >= 0.0f && mode->torchSize <= 20.0f)) {
        return 0;
      }
    } else if (strncmp(token, "check=", 6) == 0) {
      mode->check = fhAuditFindKind(token + 6);
      if (mode->check == FH_AUDIT_NONE) {
        return 0;
      }
    } else if (strncmp(token, "debug=", 6) == 0) {
      if (!parse_int(token + 6, &mode->debug)) {
        return 0;
      }
    } else {
      return 0;
    }
  }
  sModeCount++;
  return 1;
}

static int parse_plan(const char* path) {
  char line[1024];
  int number = 0;
  int ok = 1;
  FILE* file = fopen(path, "r");

  if (file == NULL) {
    fprintf(stderr, "[test] cannot open plan %s\n", path);
    return 0;
  }
  while (ok && fgets(line, sizeof(line), file) != NULL) {
    char* cursor = NULL;
    char* key;
    number++;
    line[strcspn(line, "\r\n")] = '\0';
    key = SDL_strtok_r(line, " \t", &cursor);
    if (key == NULL || key[0] == '#') {
      continue;
    }
    if (strcmp(key, "spot") == 0) {
      ok = parse_spot(&cursor);
    } else if (strcmp(key, "mode") == 0) {
      ok = parse_mode(&cursor);
    } else {
      const char* value = SDL_strtok_r(NULL, "", &cursor);
      if (value == NULL) {
        ok = 0;
      } else if (strcmp(key, "slot") == 0) {
        ok = parse_int(value, &sSlot) && sSlot >= 1 && sSlot <= 3;
      } else if (strcmp(key, "output") == 0) {
        ok = snprintf(sOutput, sizeof(sOutput), "%s", value) < (int)sizeof(sOutput);
      } else if (strcmp(key, "settle") == 0) {
        sSettleSeconds = atof(value);
      } else if (strcmp(key, "measure") == 0) {
        sMeasureSeconds = atof(value);
        ok = sMeasureSeconds > 0.0;
      } else {
        ok = 0;
      }
    }
  }
  fclose(file);
  if (!ok) {
    fprintf(stderr, "[test] plan line %d is not valid\n", number);
    return 0;
  }
  if (sSlot == 0 || sOutput[0] == '\0' || sSpotCount == 0 || sModeCount == 0) {
    fprintf(stderr, "[test] the plan needs slot, output, spot and mode lines\n");
    return 0;
  }
  return 1;
}

int fhTestActive(void) {
  if (!sChecked) {
    const char* plan = getenv("FOXHOLLOW_TEST_PLAN");
    sChecked = 1;
    if (plan != NULL && plan[0] != '\0') {
      sActive = 1;
      sPlanValid = parse_plan(plan);
    }
  }
  return sActive;
}

int fhTestValidateEnvironment(void) {
  const char* user = fhConfigUserPath();
  char path[1200];

  if (!fhTestActive()) {
    return 1;
  }
  if (!sPlanValid) {
    fprintf(stderr, "[test] failed: the plan could not be read\n");
    return 0;
  }
  if (user == NULL || fhConfigCachePath() == NULL || fhConfigMemoryCardPath() != NULL ||
      fhConfigAutosavePath() != NULL) {
    fprintf(stderr, "[test] failed: set FOXHOLLOW_USER_DIR and FOXHOLLOW_CACHE_DIR, and leave FOXHOLLOW_MEMORY_CARD "
                    "and FOXHOLLOW_AUTOSAVE unset\n");
    return 0;
  }
  snprintf(path, sizeof(path), "%s/%s", user, FH_TEST_MARKER);
  if (!SDL_GetPathInfo(path, NULL)) {
    fprintf(stderr, "[test] failed: %s is not marked as a copy\n", user);
    return 0;
  }
  return 1;
}

int fhTestSteady(void) {
  int i;
  if (!fhTestActive() || sState == FH_TEST_LOADING) {
    return 0;
  }
  for (i = 0; i < sModeCount; i++) {
    if (sModes[i].check != FH_AUDIT_NONE) {
      return 1;
    }
  }
  return 0;
}

static void enter_state(FhTestState state) {
  sState = state;
  sStateStart = SDL_GetTicksNS();
  sStateFrames = 0;
  sSampleCount = 0;
  if (state == FH_TEST_SETTLING && fhTestSteady()) {
    sfaSrand(FH_TEST_SEED);
  }
}

int fhTestLoadSave(void) {
  static u8 save[FH_TEST_SLOT_SIZE];
  char path[1024];

  sFrameLimit = fhConfigFrameLimit();
  snprintf(path, sizeof(path), "%s/results.csv", sOutput);
  sResults = fopen(path, "w");
  snprintf(path, sizeof(path), "%s/details.txt", sOutput);
  sDetails = fopen(path, "w");
  if (sResults == NULL || sDetails == NULL) {
    test_fail("cannot write to the output folder");
    return 0;
  }
  fprintf(sResults, "spot,mode,limit,capped_fps,capped_low_fps,uncapped_fps,uncapped_low_fps,uncapped_worst_ms,"
                    "game_lights,time,player_x,player_y,player_z,camera_x,camera_y,camera_z,image\n");
  if (loadSaveGame(sSlot - 1, save) == 0) {
    test_fail("the copied memory card could not be read");
    return 0;
  }
  if (save[FH_TEST_SLOT_USED_OFFSET] == 0) {
    test_fail("the save slot is empty");
    return 0;
  }
  if (trySaveGame(sSlot - 1) == 0) {
    test_fail("the save slot could not be loaded");
    return 0;
  }
  printf("[test] loaded slot %d\n", sSlot);
  enter_state(FH_TEST_LOADING);
  return 1;
}

static void write_warps(void) {
  WarpDestination raw;
  int count = getDataFileSize(MLDF_FILEID_WARPTAB_BIN) / (int)sizeof(raw);
  int i;

  for (i = 0; i < count; i++) {
    getTabEntry(&raw, MLDF_FILEID_WARPTAB_BIN, i * (int)sizeof(raw), sizeof(raw));
    fhSwapU32Array(&raw, 3);
    fhSwapU16Array(&raw.layer, 2);
    fprintf(sDetails, "warp %d pos=%.0f,%.0f,%.0f layer=%d angle=%d\n", i, raw.x, raw.y, raw.z, raw.layer, raw.angle);
  }
  fflush(sDetails);
}

static f32 distance_to(const GameObject* player, f32 x, f32 y, f32 z) {
  f32 dx = x - player->anim.worldPosX;
  f32 dy = y - player->anim.worldPosY;
  f32 dz = z - player->anim.worldPosZ;
  return sqrtf(dx * dx + dy * dy + dz * dz);
}

static void write_objects(const GameObject* player) {
  int start = 0;
  int count = 0;
  GameObject** objects = ObjList_GetObjects(&start, &count);
  int i;

  for (i = 0; objects != NULL && i < count; i++) {
    const GameObject* object = objects[i];
    f32 distance;
    if (object == NULL || object->anim.modelInstance == NULL) {
      continue;
    }
    distance = distance_to(player, object->anim.worldPosX, object->anim.worldPosY, object->anim.worldPosZ);
    if (distance <= FH_TEST_NEARBY_RANGE) {
      fprintf(sDetails, "object dll=%d def=0x%x away=%.0f pos=%.0f,%.0f,%.0f\n", object->anim.modelInstance->dllId,
              (unsigned)(u16)object->anim.romDefNo, distance, object->anim.worldPosX, object->anim.worldPosY,
              object->anim.worldPosZ);
    }
  }
}

static void write_lights(const GameObject* player) {
  float sun[3];
  fhRtSunDirection(sun);
  fprintf(sDetails, "sun dir=%.2f,%.2f,%.2f\n", sun[0], sun[1], sun[2]);
  int i;
  for (i = 0; i < gModelLightCount && i < FH_TEST_LIGHT_LIMIT; i++) {
    const ModelLightStruct* light = gModelLightList[i];
    const GameObject* owner = light->owner;
    fprintf(sDetails, "light owner_dll=%d on=%d kind=%d traced=%d away=%.0f range=%.0f color=%d,%d,%d pos=%.0f,%.0f,%.0f dir=%.2f,%.2f,%.2f\n",
            owner != NULL && owner->anim.modelInstance != NULL ? owner->anim.modelInstance->dllId : -1,
            light->enabled, light->lightKind, fhRtIsLit(light), distance_to(player, light->worldX, light->worldY, light->worldZ),
            light->attenuationFar, light->diffuseColor[0], light->diffuseColor[1], light->diffuseColor[2],
            light->worldX, light->worldY, light->worldZ, light->worldDirX, light->worldDirY, light->worldDirZ);
  }
}

static void write_shares(const GameObject* player) {
  int start = 0;
  int count = 0;
  GameObject** objects = ObjList_GetObjects(&start, &count);
  int i;
  for (i = 0; objects != NULL && i < count; i++) {
    const GameObject* object = objects[i];
    const f32 share = object != NULL ? fhRtLightShare(object) : -1.0f;
    if (share >= 0.0f) {
      fprintf(sDetails, "shadow dll=%d def=0x%x away=%.0f radius=%.1f light_share=%.3f sun_scale=%.3f\n",
              object->anim.modelInstance->dllId, (unsigned)(u16)object->anim.romDefNo,
              distance_to(player, object->anim.worldPosX, object->anim.worldPosY, object->anim.worldPosZ),
              fhRtObjectRadius(object), share, fhRtSunShadowScale());
    }
  }
}

static void restore_size(void) {
  if (sResizeFrame != 0) {
    sResizeFrame = 0;
    VISetWindowFullscreen(fhConfigFullscreen() != 0);
    VISetFrameBufferScale(fhConfigRenderScale());
  }
}

static void update_size(void) {
  static const f32 scales[] = {1.0f, 2.5f, 4.0f, 1.5f, 6.0f, 3.0f, 0.5f, 5.0f};
  if (sSpot < 0 || sSpot >= sSpotCount || sState < FH_TEST_MODE_WARMING || sState == FH_TEST_FINISHED ||
      sState == FH_TEST_CAPTURING || !sModes[sMode].resize) {
    return;
  }
  if (sResizeFrame % FH_TEST_RESIZE_FRAMES == 0) {
    VISetFrameBufferScale(scales[sResizeFrame / FH_TEST_RESIZE_FRAMES % (int)(sizeof(scales) / sizeof(scales[0]))]);
  }
  if (++sResizeFrame % FH_TEST_FULLSCREEN_FRAMES == 0) {
    VISetWindowFullscreen(!VIGetWindowFullscreen());
  }
}

static void update_tint(void) {
  GameObject* player = Obj_GetPlayerObject();
  const int wanted = sSpot >= 0 && sSpot < sSpotCount && sSpots[sSpot].hasTint;
  if (player != NULL && (wanted || sTinted)) {
    const f32* tint = sSpots[sSpot].tint;
    Obj_SetModelColorOverrideRecursive(player, (u8)tint[0], (u8)tint[1], (u8)tint[2], (u8)tint[3], (u8)wanted);
    sTinted = wanted;
  }
}

static void apply_mode(void) {
  const FhTestMode* mode = &sModes[sMode];
  int i;
  for (i = 0; i < sSpots[sSpot].bitCount; i++) {
    mainSetBits(sSpots[sSpot].bits[i][0], sSpots[sSpot].bits[i][1]);
  }
  if (sSpots[sSpot].hasMap) {
    gMinimapEnabled = (u8)sSpots[sSpot].map;
  }
  restore_size();
  fhConfigSetFrameLimit(sFrameLimit);
  fhConfigSetRt(mode->shadows, mode->lights, mode->extraLights, mode->debug);
  fhConfigSetRtTorchRange(mode->torchRange);
  fhConfigSetRtTorchSize(mode->torchSize);
  fhVkCheckSet(mode->vulkan);
  fhConfigSetRtHardware(mode->hardware);
  fhConfigSetRtSunSize(mode->sunSize);
  fhConfigSetRtAmbient(mode->ambient, mode->ambientRadius, mode->ambientIntensity);
  fhConfigSetRtReflections(mode->reflections, mode->reflectionIntensity, mode->reflectionFresnel);
  fhConfigSetRtWater(mode->water, mode->waterIntensity, mode->waterFresnel, mode->waterRipples);
  fhVkSceneSet(mode->hardware &&
               (mode->shadows || mode->lights || mode->ambient || mode->reflections || mode->water));
  fhSettingsOpen(mode->menu);
  enter_state(FH_TEST_MODE_WARMING);
}

static int next_mode(int mode) {
  char name[FH_TEST_NAME_SIZE + 2];
  while (mode < sModeCount && sSpots[sSpot].modes[0] != '\0') {
    snprintf(name, sizeof(name), ",%s,", sModes[mode].name);
    if (strstr(sSpots[sSpot].modes, name) != NULL) {
      break;
    }
    mode++;
  }
  return mode;
}

static void enter_spot(void) {
  const FhTestSpot* spot = &sSpots[sSpot];

  restore_size();
  fhConfigSetRt(0, 0, 0, 0);
  fhConfigSetRtAmbient(0, fhConfigRtAmbientRadius(), fhConfigRtAmbientIntensity());
  fhConfigSetRtReflections(0, fhConfigRtReflectionIntensity(), fhConfigRtReflectionFresnel());
  fhConfigSetRtWater(0, fhConfigRtWaterIntensity(), fhConfigRtWaterFresnel(), fhConfigRtWaterRipples());
  fhVkCheckSet(0);
  fhVkSceneSet(0);
  printf("[test] spot %s\n", spot->name);
  fflush(stdout);
  if (spot->warp < 0) {
    enter_state(FH_TEST_SETTLING);
    return;
  }
  if (spot->warp >= getDataFileSize(MLDF_FILEID_WARPTAB_BIN) / (int)sizeof(WarpDestination)) {
    test_fail("the warp number is too large");
    return;
  }
  if (spot->hasPair) {
    loadMapAndParent(spot->pair[0]);
    unlockLevel(0, 0, 1);
    lockLevel(mapGetDirIdx(spot->pair[0]), 0);
    lockLevel(mapGetDirIdx(spot->pair[1]), 1);
  }
  warpToMap(spot->warp, 0);
  if (spot->hasPosition) {
    gRcpPendingWarpDest.x = spot->position[0];
    gRcpPendingWarpDest.y = spot->position[1];
    gRcpPendingWarpDest.z = spot->position[2];
  }
  if (gRcpPendingWarpDest.x == 0.0f && gRcpPendingWarpDest.y == 0.0f && gRcpPendingWarpDest.z == 0.0f) {
    gWarpRequested = 0;
    test_fail("the warp number is unused");
    return;
  }
  if (spot->hasLayer) {
    gRcpPendingWarpDest.layer = (s16)spot->layer;
  }
  if (spot->hasAngle) {
    gRcpPendingWarpDest.angle = (s16)spot->angle;
  }
  enter_state(FH_TEST_WARPING);
}

static void start_spot(void) {
  if (++sSpot >= sSpotCount) {
    fhVkCheckSet(0);
    fhVkSceneSet(0);
    if (fhVkCheckFailed() || fhVkSceneFailed()) {
      test_fail("the Vulkan check failed");
      return;
    }
    printf("[test] finished\n");
    fflush(stdout);
    fclose(sResults);
    fclose(sDetails);
    if (sTrack != NULL) {
      fclose(sTrack);
    }
    enter_state(FH_TEST_FINISHED);
    fhRequestQuit();
    return;
  }
  if (fhTestSteady()) {
    fhConfigSetFrameLimit(0);
  }
  sMode = next_mode(0);
  if (sMode == sModeCount) {
    test_fail("a spot has no modes");
    return;
  }
  enter_spot();
}

static int compare_samples(const void* a, const void* b) {
  const float x = *(const float*)a;
  const float y = *(const float*)b;
  return (x > y) - (x < y);
}

static FhTestRate finish_rate(void) {
  FhTestRate rate = {0.0, 0.0, 0.0};
  double total = 0.0;
  double slow = 0.0;
  int slowCount = sSampleCount / 100 > 0 ? sSampleCount / 100 : 1;
  int i;

  if (sSampleCount == 0) {
    return rate;
  }
  qsort(sSamples, (size_t)sSampleCount, sizeof(sSamples[0]), compare_samples);
  for (i = 0; i < sSampleCount; i++) {
    total += sSamples[i];
  }
  for (i = sSampleCount - slowCount; i < sSampleCount; i++) {
    slow += sSamples[i];
  }
  rate.average = 1000.0 * sSampleCount / total;
  rate.low = 1000.0 * slowCount / slow;
  rate.worstMs = sSamples[sSampleCount - 1];
  return rate;
}

static void write_result(const FhTestRate* uncapped) {
  const FhTestSpot* spot = &sSpots[sSpot];
  const FhTestMode* mode = &sModes[sMode];
  const GameObject* player = test_player();
  const Camera* camera = Camera_GetCurrent();
  int seconds = gSkyState != NULL ? (int)((SkyState*)gSkyState)->timeOfDay : 0;

  fprintf(sResults, "%s,%s,%d,%.1f,%.1f,%.1f,%.1f,%.2f,%d,%02d:%02d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%s_%s.png\n",
          spot->name, mode->name, sFrameLimit, sCappedRate.average, sCappedRate.low, uncapped->average, uncapped->low,
          uncapped->worstMs, gModelLightCount, seconds / 3600, seconds / 60 % 60, player->anim.worldPosX,
          player->anim.worldPosY, player->anim.worldPosZ, camera->x, camera->y, camera->z, spot->name, mode->name);
  fflush(sResults);
  fprintf(sDetails, "spot %s mode %s camera=%.0f,%.0f,%.0f,%d,%d\n", spot->name, mode->name, camera->x, camera->y,
          camera->z, camera->yaw, camera->pitch);
  write_lights(player);
  write_shares(player);
  if (sMode == 0) {
    write_objects(player);
  }
  fflush(sDetails);
  printf("[test] %s %s: %.1f fps at the limit, %.1f fps without it\n", spot->name, mode->name, sCappedRate.average,
         uncapped->average);
  fflush(stdout);
}

static double walk_seconds(const FhTestSpot* spot) {
  double total = 0.0;
  int i;
  for (i = 0; i < spot->legCount; i++) {
    total += spot->legs[i].seconds;
  }
  return total;
}

void fhTestApplyPad(signed char* x, signed char* y, unsigned short* buttons) {
  double elapsed;
  int i;

  if (sState != FH_TEST_WALKING) {
    return;
  }
  elapsed = (double)(SDL_GetTicksNS() - sStateStart) / SDL_NS_PER_SECOND;
  for (i = 0; i < sSpots[sSpot].pressCount; i++) {
    const FhTestPress* press = &sSpots[sSpot].presses[i];
    const double since = elapsed - press->start;
    if (since >= 0.0 && since < press->seconds &&
        (press->every <= 0.0f || fmod(since, press->every) < press->every * 0.5f)) {
      *buttons |= (unsigned short)press->buttons;
    }
  }
  for (i = 0; i < sSpots[sSpot].legCount; i++) {
    const FhTestLeg* leg = &sSpots[sSpot].legs[i];
    if (elapsed < leg->seconds) {
      *x = (signed char)leg->stick[0];
      *y = (signed char)leg->stick[1];
      return;
    }
    elapsed -= leg->seconds;
  }
}

static void launch_arwing(void) {
  GameObject* arwing = find_object(FH_TEST_LANDED_ARWING);
  if (arwing != NULL) {
    landed_arwing_runTargetSequence(arwing);
  } else {
    test_fail("there is no landed Arwing");
  }
}

static int request_walk_frame(void) {
  const GameObject* player = test_player();
  const Camera* camera = Camera_GetCurrent();
  char path[1024];

  snprintf(path, sizeof(path), "%s/%s_%s_%03d.png", sOutput, sSpots[sSpot].name, sModes[sMode].name, sFrame);
  if (!fhCaptureRequest(path)) {
    return 0;
  }
  if (sTrack == NULL) {
    snprintf(path, sizeof(path), "%s/track.csv", sOutput);
    sTrack = fopen(path, "w");
    if (sTrack == NULL) {
      return 0;
    }
    fprintf(sTrack, "spot,mode,frame,seconds,player_x,player_y,player_z,camera_x,camera_y,camera_z,yaw,pitch,map_type,light_share,shadow_scale,camera_mode,player_alpha,player_traced\n");
  }
  fprintf(sTrack, "%s,%s,%d,%.3f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%d,%d,%.3f,%.3f,0x%x,%d,%d\n", sSpots[sSpot].name, sModes[sMode].name,
          sFrame, (double)(SDL_GetTicksNS() - sStateStart) / SDL_NS_PER_SECOND,
          player != NULL ? player->anim.worldPosX : 0.0f, player != NULL ? player->anim.worldPosY : 0.0f,
          player != NULL ? player->anim.worldPosZ : 0.0f, camera->x, camera->y, camera->z, camera->yaw, camera->pitch,
          (int)getCurMapType(), player != NULL ? fhRtLightShare(player) : -1.0f, fhRtSunShadowScale(), (*gCameraInterface)->getMode(),
          player != NULL ? player->anim.alpha : 0, player != NULL ? fhRtIsTraced(player) : 0);
  sFrame++;
  sFramePending = 1;
  return 1;
}

static void update_walk(double elapsed) {
  const f32 shot = sSpots[sSpot].shotTime;
  if (shot > 0.0f && !sShotFired && elapsed >= shot) {
    GameObject* player = test_player();
    sShotFired = 1;
    staffShootFireball(player, player->extra, 0.0f);
  }
  if (sSpots[sSpot].launchTime > 0.0f && !sShotFired && elapsed >= sSpots[sSpot].launchTime) {
    sShotFired = 1;
    launch_arwing();
    if (sState != FH_TEST_WALKING) {
      return;
    }
  }
  const int finished = elapsed >= walk_seconds(&sSpots[sSpot]) || sFrame >= FH_TEST_FRAME_LIMIT;
  const FhCaptureStatus status = sFramePending ? fhCapturePoll() : FH_CAPTURE_DONE;

  if (status == FH_CAPTURE_DONE) {
    sFramePending = 0;
  }
  if (status == FH_CAPTURE_FAILED) {
    test_fail("a frame could not be saved");
  } else if (status == FH_CAPTURE_DONE && !finished) {
    if (elapsed >= sFrame * sSpots[sSpot].frameGap && !request_walk_frame()) {
      test_fail("a frame could not be requested");
    }
  } else if (status == FH_CAPTURE_DONE) {
    if ((sMode = next_mode(sMode + 1)) < sModeCount) {
      enter_spot();
    } else {
      start_spot();
    }
  }
}

void fhTestApplyCamera(void) {
  Camera* camera;
  const f32* values;

  if (!fhTestActive() || sSpot < 0 || sSpot >= sSpotCount || !sSpots[sSpot].hasCamera || sState < FH_TEST_SETTLING) {
    return;
  }
  values = sSpots[sSpot].camera;
  camera = Camera_GetCurrent();
  camera->x = values[0];
  camera->y = values[1];
  camera->z = values[2];
  camera->yaw = (s16)(int)values[3];
  camera->pitch = (s16)(int)values[4];
  camera->roll = 0;
  camera->worldX = camera->x;
  camera->worldY = camera->y;
  camera->worldZ = camera->z;
  camera->worldYaw = camera->yaw;
  camera->worldPitch = camera->pitch;
  camera->worldRoll = 0;
}

static void finish_mode(void) {
  if ((sMode = next_mode(sMode + 1)) < sModeCount) {
    apply_mode();
  } else {
    start_spot();
  }
}

void fhTestUpdate(void) {
  Uint64 now;
  double elapsed;
  double frameMs;

  if (!fhTestActive() || sStateStart == 0 || sState == FH_TEST_FINISHED) {
    return;
  }
  now = SDL_GetTicksNS();
  elapsed = (double)(now - sStateStart) / SDL_NS_PER_SECOND;
  if (fhTestSteady() && (sState == FH_TEST_SETTLING || sState == FH_TEST_MODE_WARMING)) {
    elapsed = sStateFrames++ / FH_TEST_STEADY_RATE;
  }
  frameMs = (double)(now - sLastFrame) / SDL_NS_PER_MS;
  sLastFrame = now;

  if (gSkyState != NULL && sSpot >= 0 && sSpots[sSpot].time >= 0.0f) {
    ((SkyState*)gSkyState)->timeOfDay = sSpots[sSpot].time;
  }
  if ((sState == FH_TEST_MEASURE_CAPPED || sState == FH_TEST_MEASURE_UNCAPPED) && sSampleCount < FH_TEST_SAMPLE_LIMIT) {
    sSamples[sSampleCount++] = (float)frameMs;
  }
  if (sState > FH_TEST_WARPING && test_player() == NULL &&
      (sState != FH_TEST_WALKING || sSpots[sSpot].launchTime <= 0.0f)) {
    test_fail("the player disappeared");
    return;
  }

  update_size();
  update_tint();

  switch (sState) {
  case FH_TEST_LOADING:
  case FH_TEST_WARPING:
    if (test_player() != NULL && getSaveGameLoadStatus() == 0 && gWarpRequested == 0 &&
        gArrivedWarpIndex < 0) {
      if (sState == FH_TEST_WARPING) {
        enter_state(FH_TEST_SETTLING);
      } else if (elapsed > 3.0) {
        write_warps();
        start_spot();
      }
    } else if (elapsed > FH_TEST_LOAD_TIMEOUT) {
      test_fail("the map did not load in time");
    }
    break;
  case FH_TEST_SETTLING:
    if (elapsed >= sSettleSeconds) {
      apply_mode();
    }
    break;
  case FH_TEST_MODE_WARMING:
    if (elapsed >= FH_TEST_MODE_WARMUP && sModes[sMode].check != FH_AUDIT_NONE) {
      if (!fhAuditStart((FhAuditKind)sModes[sMode].check, sSpots[sSpot].name, sModes[sMode].name, sSpots[sSpot].area,
                        sOutput)) {
        test_fail("cannot write the accuracy table");
        return;
      }
      enter_state(FH_TEST_CHECKING);
    } else if (elapsed >= FH_TEST_MODE_WARMUP && fhTestSteady()) {
      finish_mode();
    } else if (elapsed >= FH_TEST_MODE_WARMUP && sSpots[sSpot].legCount > 0) {
      sFrame = 0;
      sFramePending = 0;
      sShotFired = 0;
      enter_state(FH_TEST_WALKING);
    } else if (elapsed >= FH_TEST_MODE_WARMUP) {
      char path[1024];
      snprintf(path, sizeof(path), "%s/%s_%s.png", sOutput, sSpots[sSpot].name, sModes[sMode].name);
      if (!fhCaptureRequest(path)) {
        test_fail("a screenshot was still pending");
        return;
      }
      enter_state(FH_TEST_CAPTURING);
    }
    break;
  case FH_TEST_CAPTURING: {
    FhCaptureStatus status = fhCapturePoll();
    if (status == FH_CAPTURE_DONE) {
      enter_state(FH_TEST_CAPPED_WARMING);
    } else if (status == FH_CAPTURE_FAILED || elapsed > FH_TEST_LOAD_TIMEOUT) {
      test_fail("a screenshot could not be saved");
    }
    break;
  }
  case FH_TEST_WALKING:
    update_walk(elapsed);
    break;
  case FH_TEST_CHECKING:
    if (fhAuditUpdate()) {
      finish_mode();
    }
    break;
  case FH_TEST_CAPPED_WARMING:
    if (elapsed >= FH_TEST_RATE_WARMUP) {
      enter_state(FH_TEST_MEASURE_CAPPED);
    }
    break;
  case FH_TEST_MEASURE_CAPPED:
    if (elapsed >= sMeasureSeconds) {
      sCappedRate = finish_rate();
      fhConfigSetFrameLimit(0);
      enter_state(FH_TEST_UNCAPPED_WARMING);
    }
    break;
  case FH_TEST_UNCAPPED_WARMING:
    if (elapsed >= FH_TEST_RATE_WARMUP) {
      enter_state(FH_TEST_MEASURE_UNCAPPED);
    }
    break;
  case FH_TEST_MEASURE_UNCAPPED:
    if (elapsed >= sMeasureSeconds) {
      FhTestRate rate = finish_rate();
      write_result(&rate);
      fhConfigSetFrameLimit(sFrameLimit);
      finish_mode();
    }
    break;
  default:
    break;
  }
}
