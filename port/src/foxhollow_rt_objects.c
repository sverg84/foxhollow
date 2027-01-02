#include "foxhollow_audit.h"
#include "foxhollow_compat.h"
#include "foxhollow_config.h"
#include "foxhollow_rt.h"
#include "foxhollow_vk.h"

#include <stdint.h>
#include <string.h>

#include "dlls/objects/198_AnimatedObj.h"
#include "game/objects/object.h"
#include "main/camera_interface.h"
#include "main/dll/dll_0044_cameramodeviewfinder.h"
#include "main/dll/player.h"
#include "main/dll/player_objects.h"
#include "main/frustum.h"
#include "main/model.h"
#include "main/obj_list.h"
#include "main/objanim_internal.h"
#include "main/objprint_render.h"

#define FH_RT_HIDDEN_LIMIT 1024
#define FH_RT_KNOWN_OBJECTS 4096
#define FH_RT_KNOWN_PROBES 8
#define FH_RT_CHILD_LIMIT 5
#define FH_RT_CHILD_DEPTH 3
#define FH_RT_SAVED_OBJECTS 32
#define FH_RT_BLEND_CHANNELS 3
#define FH_RT_FRUSTUM_PLANES 5
#define FH_RT_SHADOW_DROP 1000.0f
#define FH_RT_SHADOW_LIMIT 6000.0f
#define FH_RT_BOUNDS_MARGIN 1.25f
#define FH_RT_FADED_LIMIT 2
#define FH_RT_EFFECT_MARGIN 40.0f
#define FH_RT_ARWING_MODEL 1152
#define FH_RT_GUT_CAVITY 481
#define FH_RT_ANIMATED_DLL 198
#define FH_RT_PLATFORM_DLL 543
#define FH_RT_HOLOGRAM_MODEL 457
#define FH_RT_CAMERA_RELATIVE 0x4
#define FH_RT_BILLBOARD 0x8
#define FH_RT_COMMUNICATOR 0x40
#define FH_RT_PLACEHOLDER 0x1
#define FH_RT_UNLIT 0x9
#define FH_RT_SEE_THROUGH 0x80
#define FH_RT_HULL_LIMIT 4
#define FH_RT_HULL_REACH 400.0f

extern f32 playerMapOffsetX;
extern f32 playerMapOffsetZ;
GameObject* Obj_GetPlayerObject(void);

typedef enum FhRtKind {
    FH_RT_KIND_NONE,
    FH_RT_KIND_SOLID,
    FH_RT_KIND_GLOW
} FhRtKind;

typedef struct FhRtKnownObject {
    const GameObject* object;
    const void* placement;
    s16 type;
    u8 drawn;
} FhRtKnownObject;

typedef struct FhRtSavedObject {
    GameObject* object;
    ObjModel* model;
    GameObject objectState;
    ObjModel modelState;
    ObjAnimState animations[2];
    ObjModelBlendChannel channels[FH_RT_BLEND_CHANNELS];
} FhRtSavedObject;

static const s16 sUndrawnDlls[] = {216, 220, 224, 225, 240, 299, 304, 385, 398, 407, 414, 419, 445, 472, 486,
                                   487, 498, 516, 519, 524, 535, 540, 548, 554, 596, 636, 690, 698};
static const s16 sSolidDlls[] = {198, 201, 217, 218, 237, 274, 296, 302, 331, 363, 467, 482,
                                 518, 543, 644, 667, 671, 672};
static const s16 sGlowDlls[] = {227, 359, 493, 494, 495, 499, 501, 550, 667, 668};
static FhRtKnownObject sKnown[FH_RT_KNOWN_OBJECTS];
static FhRtSavedObject sSaved[FH_RT_SAVED_OBJECTS];
static int sSavedCount;
static GameObject* sHidden[FH_RT_HIDDEN_LIMIT];
static int sHiddenCount;
static GameObject* sFaded[FH_RT_FADED_LIMIT];
static f32 sHulls[FH_RT_HULL_LIMIT][3];
static int sHullCount;
static int sDrawPart;

static FhRtKnownObject* fhRtFindKnown(const GameObject* obj, int add)
{
    const u32 start = (u32)(((uintptr_t)obj >> 4) * 2654435761u) >> 20;
    int i;
    for (i = 0; i < FH_RT_KNOWN_PROBES; i++)
    {
        FhRtKnownObject* known = &sKnown[(start + i) % FH_RT_KNOWN_OBJECTS];
        if (known->object == obj || (add && known->object == NULL))
            return known;
    }
    return add ? &sKnown[start] : NULL;
}

static void fhRtMarkModel(const GameObject* obj, int depth, void (*mark)(const void*))
{
    int i;
    if (depth == FH_RT_CHILD_DEPTH)
        return;
    if (obj->anim.modelBanks != NULL && obj->anim.modelBanks[obj->anim.bankIndex] != NULL)
    {
        const ObjModel* model = obj->anim.modelBanks[obj->anim.bankIndex];
        mark(model->vtxBuf[0]);
        mark(model->vtxBuf[1]);
        mark(model->file->vertices);
    }
    for (i = 0; i < obj->childCount && i < FH_RT_CHILD_LIMIT; i++)
    {
        if (obj->childObjs[i] != NULL)
            fhRtMarkModel(obj->childObjs[i], depth + 1, mark);
    }
}

static int fhRtHasModel(const GameObject* obj, int model)
{
    const ObjModelInstance* def = obj->anim.modelInstance;
    return def->modelCount > 0 && def->modelFileIds != NULL && def->modelFileIds[0] == model;
}

static int fhRtIsArwing(const GameObject* obj)
{
    return fhRtHasModel(obj, FH_RT_ARWING_MODEL);
}

static int fhRtHasDll(const s16* dlls, size_t count, s16 dll)
{
    size_t i;
    for (i = 0; i < count; i++)
    {
        if (dlls[i] == dll)
            return 1;
    }
    return 0;
}

static int fhRtCountSolid(const ModelFileHeader* file)
{
    int count = 0;
    int i;
    for (i = 0; i < file->renderOpCount; i++)
        count += (file->renderOps[i].flags & SHADER_FLAG_FORCE_BLEND) == 0;
    return count;
}

static FhRtKind fhRtSeeThroughKind(const GameObject* obj)
{
    const ObjModelInstance* def = obj->anim.modelInstance;
    const ObjModel* model = obj->anim.modelBanks != NULL ? obj->anim.modelBanks[obj->anim.bankIndex] : NULL;
    const ModelFileHeader* file;
    if (((obj->anim.flags & FH_RT_SEE_THROUGH) == 0 && (def->flags & OBJDEF_FLAG_FORCE_ALPHA_SORT) == 0) ||
        fhRtIsArwing(obj) || model == NULL || model->renderAttachment != NULL || model->renderCallback != NULL ||
        model->postRenderCallback != NULL || (def->flags & OBJDEF_FLAG_DEFERRED_RENDER) != 0 ||
        (def->renderFlags & (OBJDEF_RENDERFLAG_DEFERRED_RENDER | FH_RT_BILLBOARD | FH_RT_COMMUNICATOR)) != 0)
        return FH_RT_KIND_NONE;
    if (def->dllId == FH_RT_ANIMATED_DLL && obj->extra != NULL &&
        (((const AnimatedObjState*)obj->extra)->sequence.stateFlags & FH_RT_CAMERA_RELATIVE) != 0)
        return FH_RT_KIND_NONE;
    file = model->file;
    if ((file->flags & (MODEL_FLAG_NO_DEPTH_TEST | FH_RT_PLACEHOLDER)) != 0 || fhRtCountSolid(file) == 0)
        return FH_RT_KIND_NONE;
    if (fhRtHasModel(obj, FH_RT_HOLOGRAM_MODEL))
        return FH_RT_KIND_GLOW;
    if ((file->shaderFlags & FH_RT_UNLIT) == 0 || def->dllId == FH_RT_PLATFORM_DLL)
        return fhRtHasDll(sSolidDlls, sizeof(sSolidDlls) / sizeof(sSolidDlls[0]), def->dllId) ? FH_RT_KIND_SOLID
                                                                                             : FH_RT_KIND_NONE;
    return fhRtHasDll(sGlowDlls, sizeof(sGlowDlls) / sizeof(sGlowDlls[0]), def->dllId) ? FH_RT_KIND_GLOW
                                                                                      : FH_RT_KIND_NONE;
}

static int fhRtTracesObjects(void)
{
    return fhRtShadows() || fhRtLights() || fhRtAmbient() || fhRtReflections() || fhRtWater();
}

int fhRtDrawsSolid(const GameObject* obj)
{
    return obj->anim.renderAlpha == 0xff && fhRtTracesObjects() && fhRtSeeThroughKind(obj) == FH_RT_KIND_SOLID;
}

int fhRtGlows(const GameObject* obj)
{
    return obj->anim.renderAlpha == 0xff && (fhRtReflections() || fhRtWater()) &&
           fhRtSeeThroughKind(obj) == FH_RT_KIND_GLOW;
}

int fhRtDrawsEarly(const GameObject* obj)
{
    const ObjModel* model;
    if (!fhRtIsArwing(obj) || !fhRtTracesObjects())
        return 0;
    model = obj->anim.modelBanks != NULL ? obj->anim.modelBanks[obj->anim.bankIndex] : NULL;
    return model != NULL && model->renderAttachment == NULL && obj->anim.renderAlpha == 0xff &&
           (obj->anim.modelInstance->flags & (OBJDEF_FLAG_FORCE_ALPHA_SORT | OBJDEF_FLAG_DEFERRED_RENDER)) == 0 &&
           (obj->anim.modelInstance->renderFlags & OBJDEF_RENDERFLAG_DEFERRED_RENDER) == 0;
}

void fhRtSetDrawPart(int part)
{
    sDrawPart = part;
}

int fhRtDrawPart(void)
{
    return sDrawPart;
}

void fhRtAddHull(const GameObject* obj)
{
    if (sHullCount < FH_RT_HULL_LIMIT)
    {
        sHulls[sHullCount][0] = obj->anim.worldPosX - playerMapOffsetX;
        sHulls[sHullCount][1] = obj->anim.worldPosY;
        sHulls[sHullCount][2] = obj->anim.worldPosZ - playerMapOffsetZ;
        sHullCount++;
    }
}

int fhRtHullInView(void)
{
    return sHullCount != 0;
}

static int fhRtSphereReachesHull(f32 x, f32 y, f32 z, f32 radius)
{
    int i;
    for (i = 0; i < sHullCount; i++)
    {
        const f32 dx = sHulls[i][0] - x;
        const f32 dy = sHulls[i][1] - y;
        const f32 dz = sHulls[i][2] - z;
        const f32 reach = FH_RT_HULL_REACH + radius;
        if (dx * dx + dy * dy + dz * dz < reach * reach)
            return 1;
    }
    return 0;
}

static int fhRtReachesHull(const GameObject* obj, f32 margin)
{
    return fhRtReflectionsDrawn() &&
           fhRtSphereReachesHull(obj->anim.worldPosX - playerMapOffsetX, obj->anim.worldPosY,
                                 obj->anim.worldPosZ - playerMapOffsetZ, fhRtObjectRadius(obj) + margin);
}

void fhRtMarkObject(const GameObject* obj)
{
    const s16 type = obj->anim.modelInstance->shadowType;
    const ObjModelState* state = obj->anim.modelState;
    if (fhVkSceneActive() && fhRtIsArwing(obj))
        fhRtMarkModel(obj, FH_RT_CHILD_DEPTH - 1, fhVkSceneMarkHull);
    if (fhVkSceneActive() && obj->anim.modelInstance->dllId == FH_RT_GUT_CAVITY)
        fhRtMarkModel(obj, 0, fhVkSceneMarkRoom);
    if (fhVkSceneActive() && state != NULL && (state->flags & OBJ_MODEL_STATE_SHADOW_VISIBLE) != 0 &&
        (type == OBJ_SHADOW_TYPE_BIG_BOX || type == OBJ_SHADOW_TYPE_MODEL_GEOMETRIC || type == OBJ_SHADOW_TYPE_CRASH))
        fhRtMarkModel(obj, 0, fhVkSceneMarkCharacter);
}

int fhRtIsTraced(const GameObject* obj)
{
    const ObjModel* model = obj->anim.modelBanks != NULL ? obj->anim.modelBanks[obj->anim.bankIndex] : NULL;
    return model != NULL && (fhVkSceneContains(model->vtxBuf[0]) || fhVkSceneContains(model->vtxBuf[1]) ||
                             fhVkSceneContains(model->file->vertices));
}

void fhRtRecordDrawn(const GameObject* obj, int drawn)
{
    FhRtKnownObject* known = fhRtFindKnown(obj, 1);
    known->object = obj;
    known->placement = obj->anim.placementData;
    known->type = obj->anim.romDefNo;
    known->drawn = drawn != 0;
}

void fhRtObjectDrawn(const GameObject* obj, int drawn)
{
    if (fhVkSceneActive())
        fhRtRecordDrawn(obj, drawn);
}

static int fhRtDrawsModel(const GameObject* obj)
{
    const FhRtKnownObject* known = fhRtFindKnown(obj, 0);
    u32 i;
    if (known != NULL && known->placement == obj->anim.placementData && known->type == obj->anim.romDefNo)
        return known->drawn;
    if (obj->anim.dll == NULL)
        return 1;
    for (i = 0; i < sizeof(sUndrawnDlls) / sizeof(sUndrawnDlls[0]); i++)
    {
        if (obj->anim.modelInstance->dllId == sUndrawnDlls[i])
            return 0;
    }
    return 1;
}

int fhRtHasBlendedPart(const GameObject* obj)
{
    const ModelFileHeader* file = obj->anim.modelBanks[obj->anim.bankIndex]->file;
    return fhRtCountSolid(file) != file->renderOpCount && fhRtDrawsModel(obj);
}

static int fhRtIsFaded(const GameObject* obj)
{
    return obj == sFaded[0] || obj == sFaded[1];
}

static int fhRtCanCapture(const GameObject* obj)
{
    const GameObject* parent = obj->anim.parent;
    const ObjModel* model;
    const int faded = fhRtIsFaded(obj);
    const FhRtKind kind = fhRtSeeThroughKind(obj);
    if ((obj->anim.renderAlpha != 0xff && !faded) || obj->ownerObj != NULL || (obj->objectFlags & OBJECT_OBJFLAG_FREED) != 0 ||
        (obj->anim.flags & (OBJANIM_FLAG_HIDDEN | (fhRtIsArwing(obj) || kind != FH_RT_KIND_NONE ? 0 : FH_RT_SEE_THROUGH))) != 0 ||
        (parent != NULL && (parent->anim.flags & OBJANIM_FLAG_HIDDEN) != 0))
        return 0;
    if ((obj->anim.modelInstance->flags &
         ((kind != FH_RT_KIND_NONE ? 0 : OBJDEF_FLAG_FORCE_ALPHA_SORT) | OBJDEF_FLAG_DEFERRED_RENDER | (faded ? 0 : OBJDEF_FLAG_RENDER_WHEN_INVISIBLE))) != 0 ||
        (obj->anim.modelInstance->renderFlags & OBJDEF_RENDERFLAG_DEFERRED_RENDER) != 0)
        return 0;
    if (obj->anim.modelBanks == NULL)
        return 0;
    model = (const ObjModel*)obj->anim.modelBanks[obj->anim.bankIndex];
    return model != NULL && model->renderAttachment == NULL && fhRtDrawsModel(obj);
}

void fhRtMarkLamp(const GameObject* obj)
{
    fhRtMarkModel(obj, 0, fhVkSceneMarkLamp);
}

f32 fhRtObjectRadius(const GameObject* obj)
{
    return obj->anim.hitboxScale * obj->anim.rootMotionScale * FH_RT_BOUNDS_MARGIN;
}

int fhRtSweepReachesView(f32 x, f32 y, f32 z, f32 radius, const f32* sun, f32 length)
{
    int i;
    for (i = 0; i < FH_RT_FRUSTUM_PLANES; i++)
    {
        const FrustumPlane* plane = &gViewFrustumPlanes[i];
        const f32 start = plane->normalX * x + plane->normalY * y + plane->normalZ * z + plane->distance;
        const f32 travel = -length * (plane->normalX * sun[0] + plane->normalY * sun[1] + plane->normalZ * sun[2]);
        if (start + (travel > 0.0f ? travel : 0.0f) + radius < 0.0f)
            return 0;
    }
    return 1;
}

static int fhRtReachesView(const GameObject* obj, const f32* sun, f32 length, f32 margin)
{
    return fhRtSweepReachesView(obj->anim.worldPosX - playerMapOffsetX, obj->anim.worldPosY,
                                obj->anim.worldPosZ - playerMapOffsetZ, fhRtObjectRadius(obj) + margin, sun, length);
}

static int fhRtSphereReachesReflection(f32 x, f32 y, f32 z, f32 radius, f32 low, f32 high)
{
    static const f32 down[3] = {0.0f, -1.0f, 0.0f};
    return y + radius >= low &&
           fhRtSweepReachesView(x, 2.0f * low - y, z, radius, down, 2.0f * (high - low));
}

static int fhRtReachesReflection(const GameObject* obj, f32 low, f32 high, f32 margin)
{
    return fhRtSphereReachesReflection(obj->anim.worldPosX - playerMapOffsetX, obj->anim.worldPosY,
                                       obj->anim.worldPosZ - playerMapOffsetZ, fhRtObjectRadius(obj) + margin, low,
                                       high);
}

int fhRtReflectsSphere(f32 x, f32 y, f32 z, f32 radius)
{
    f32 low;
    f32 high;
    return (fhRtReflectionsDrawn() && fhRtSphereReachesHull(x, y, z, radius)) ||
           (fhVkSceneFloors(&low, &high) && fhRtSphereReachesReflection(x, y, z, radius, low, high));
}

int fhRtReflectsObject(const GameObject* obj)
{
    f32 low;
    f32 high;
    return (fhRtReflectionsDrawn() || fhRtWaterDrawn()) && (obj->anim.flags & OBJANIM_FLAG_HIDDEN) == 0 &&
           (fhRtReachesHull(obj, FH_RT_EFFECT_MARGIN) ||
            (fhVkSceneFloors(&low, &high) && fhRtReachesReflection(obj, low, high, FH_RT_EFFECT_MARGIN)));
}

static int fhRtReachesLight(const GameObject* obj)
{
    return fhRtLightReachesView(obj->anim.worldPosX - playerMapOffsetX, obj->anim.worldPosY,
                                obj->anim.worldPosZ - playerMapOffsetZ, fhRtObjectRadius(obj));
}

static int fhRtSaveObject(GameObject* obj, int depth)
{
    FhRtSavedObject* saved;
    int i;
    if (sSavedCount == FH_RT_SAVED_OBJECTS || depth == FH_RT_CHILD_DEPTH)
        return 0;
    saved = &sSaved[sSavedCount++];
    saved->object = obj;
    saved->objectState = *obj;
    saved->model = NULL;
    if (obj->anim.modelBanks != NULL && obj->anim.modelBanks[obj->anim.bankIndex] != NULL)
    {
        ObjModel* model = (ObjModel*)obj->anim.modelBanks[obj->anim.bankIndex];
        saved->model = model;
        saved->modelState = *model;
        if (model->animStateA != NULL)
            saved->animations[0] = *model->animStateA;
        if (model->animStateB != NULL)
            saved->animations[1] = *model->animStateB;
        if (model->blendChannels != NULL)
            memcpy(saved->channels, model->blendChannels, sizeof(saved->channels));
    }
    obj->afterBonesCallback = NULL;
    for (i = 0; i < obj->childCount && i < FH_RT_CHILD_LIMIT; i++)
    {
        if (obj->childObjs[i] != NULL && !fhRtSaveObject(obj->childObjs[i], depth + 1))
            return 0;
    }
    return 1;
}

static void fhRtRestoreObjects(void)
{
    while (sSavedCount > 0)
    {
        FhRtSavedObject* saved = &sSaved[--sSavedCount];
        ObjModel* model = saved->model;
        *saved->object = saved->objectState;
        if (model == NULL)
            continue;
        *model = saved->modelState;
        if (model->animStateA != NULL)
            *model->animStateA = saved->animations[0];
        if (model->animStateB != NULL)
            *model->animStateB = saved->animations[1];
        if (model->blendChannels != NULL)
            memcpy(model->blendChannels, saved->channels, sizeof(saved->channels));
    }
}

static int fhRtIsListed(const GameObject* obj)
{
    int first = 0;
    int count = 0;
    int i;
    GameObject** objects = ObjList_GetObjects(&first, &count);
    for (i = 0; i < count; i++)
    {
        if (objects[i] == obj)
            return 1;
    }
    return 0;
}

void fhRtBeginHiddenObjects(void)
{
    sHiddenCount = 0;
    sHullCount = 0;
}

void fhRtHideObject(GameObject* obj)
{
    if (sHiddenCount < FH_RT_HIDDEN_LIMIT)
        sHidden[sHiddenCount++] = obj;
}

static void fhRtFindFaded(void)
{
    GameObject* player = Obj_GetPlayerObject();
    int i;
    int j;
    memset(sFaded, 0, sizeof(sFaded));
    if (player == NULL || player->anim.alpha == 0xff ||
        (*gCameraInterface)->getMode() != CAMERA_MODE_VIEWFINDER_RESOURCE_ID)
        return;
    sFaded[0] = player;
    Player_GetHeldObject(player, &sFaded[1]);
    for (i = 0; i < FH_RT_FADED_LIMIT; i++)
    {
        for (j = 0; j < sHiddenCount && sHidden[j] != sFaded[i]; j++)
            ;
        if (sFaded[i] != NULL && j == sHiddenCount)
            fhRtHideObject(sFaded[i]);
    }
}

static void fhRtCaptureObject(GameObject* obj)
{
    if (fhRtIsFaded(obj))
    {
        obj->anim.alpha = 0xff;
        obj->anim.renderAlpha = 0xff;
    }
    if (obj == sFaded[0])
        playerCapture(obj);
    else
        objRenderModel(obj);
}

void fhRtCaptureHiddenObjects(void)
{
    f32 sun[3];
    f32 length = 0.0f;
    const f32 margin = fhRtAmbient() ? fhConfigRtAmbientRadius() : 0.0f;
    f32 low;
    f32 high;
    const int reflections = (fhRtReflectionsDrawn() || fhRtWaterDrawn()) && fhVkSceneFloors(&low, &high);
    const int hulls = fhRtReflectionsDrawn() && sHullCount != 0;
    int visible;
    int lights;
    int i;
    if (!fhVkSceneActive())
        return;
    lights = fhRtGatherLights();
    fhRtSunDirection(sun);
    if (fhRtShadows() && fhRtSunPresence() > 0.0f && sun[1] > 0.0f)
    {
        length = FH_RT_SHADOW_DROP / sun[1];
        if (length > FH_RT_SHADOW_LIMIT)
            length = FH_RT_SHADOW_LIMIT;
    }
    visible = length > 0.0f || margin > 0.0f;
    if (!visible && !reflections && !hulls && lights == 0)
        return;
    fhRtFindFaded();
    fhVkSceneHidden(1);
    objSetCapturePass(1);
    objRenderInvalidateStateCache();
    for (i = 0; i < sHiddenCount; i++)
    {
        GameObject* obj = sHidden[i];
        int glows;
        if (!fhRtIsListed(obj) || !fhRtCanCapture(obj) ||
            !fhAuditAllObjects() && !fhRtIsFaded(obj) && (!(visible && fhRtReachesView(obj, sun, length, margin)) &&
             !(reflections && fhRtReachesReflection(obj, low, high, 0.0f)) &&
             !(hulls && fhRtReachesHull(obj, 0.0f)) && !(lights != 0 && fhRtReachesLight(obj))))
            continue;
        glows = fhRtSeeThroughKind(obj) == FH_RT_KIND_GLOW;
        if (glows && !(reflections && fhRtReachesReflection(obj, low, high, 0.0f)) &&
            !(hulls && fhRtReachesHull(obj, 0.0f)))
            continue;
        if (glows)
            fhRtMarkModel(obj, 0, fhVkSceneMarkGlow);
        if (fhRtSaveObject(obj, 0))
        {
            fhVkSceneCountHidden();
            fhRtMarkObject(obj);
            fhRtCaptureObject(obj);
        }
        fhRtRestoreObjects();
    }
    objRenderInvalidateStateCache();
    objSetCapturePass(0);
    fhVkSceneHidden(0);
}
