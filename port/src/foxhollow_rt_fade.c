#include "foxhollow_compat.h"
#include "foxhollow_rt.h"
#include "foxhollow_rt_internal.h"
#include "foxhollow_vk.h"

#include <math.h>
#include <string.h>

#include "game/objects/object.h"
#include "main/frame_timing.h"

#define FH_RT_FADE_KEEP 2
#define FH_RT_FADE_RATE 0.15f

extern f32 playerMapOffsetX;
extern f32 playerMapOffsetZ;

typedef struct FhRtShadowOwner {
    const GameObject* object;
    f32 position[3];
    f32 height;
    f32 share;
    u32 id;
    u32 lastSeen;
    int known;
} FhRtShadowOwner;

static FhRtShadowOwner sOwners[FH_VK_PROBE_LIMIT];
static u32 sFrame;
static u32 sLastId;
static int sLightsDrawn;

void fhRtSetLightsDrawn(int drawn)
{
    sLightsDrawn = drawn;
}

static int fhRtOwnerAlive(const FhRtShadowOwner* owner)
{
    return owner->object != NULL && sFrame - owner->lastSeen <= FH_RT_FADE_KEEP;
}

void fhRtPlaceProbes(void)
{
    FhVkProbe probes[FH_VK_PROBE_LIMIT];
    u32 count = 0;
    int i;
    sFrame++;
    for (i = 0; i < FH_VK_PROBE_LIMIT; i++)
    {
        const FhRtShadowOwner* owner = &sOwners[i];
        FhVkProbe* probe = &probes[count];
        if (!fhRtOwnerAlive(owner))
            continue;
        memset(probe, 0, sizeof(*probe));
        probe->position[0] = owner->position[0] - playerMapOffsetX;
        probe->position[1] = owner->position[1];
        probe->position[2] = owner->position[2] - playerMapOffsetZ;
        probe->height = owner->height;
        probe->id = owner->id;
        fhRtFindCarriedLights(owner->object, probe->position, owner->height, probe->skipped);
        count++;
    }
    fhVkSceneSetProbes(probes, count);
}

static FhRtShadowOwner* fhRtFindOwner(const GameObject* obj)
{
    FhRtShadowOwner* empty = NULL;
    int i;
    for (i = 0; i < FH_VK_PROBE_LIMIT; i++)
    {
        FhRtShadowOwner* owner = &sOwners[i];
        if (!fhRtOwnerAlive(owner))
        {
            if (empty == NULL)
                empty = owner;
        }
        else if (owner->object == obj)
        {
            return owner;
        }
    }
    if (empty != NULL)
    {
        memset(empty, 0, sizeof(*empty));
        empty->object = obj;
        empty->id = ++sLastId;
    }
    return empty;
}

float fhRtNativeShadowScale(const GameObject* obj)
{
    const f32 sun = fhRtSunShadowScale();
    FhRtShadowOwner* owner;
    f32 target = 0.0f;
    if (!fhRtLights())
        return sun;
    owner = fhRtFindOwner(obj);
    if (owner == NULL)
        return sun;
    owner->position[0] = obj->anim.worldPosX;
    owner->position[1] = obj->anim.worldPosY;
    owner->position[2] = obj->anim.worldPosZ;
    owner->height = fhRtObjectRadius(obj);
    owner->lastSeen = sFrame;
    if (fhVkProbeResult(owner->id, &target))
    {
        if (!sLightsDrawn)
            target = 0.0f;
        owner->share += (target - owner->share) * (owner->known ? 1.0f - powf(1.0f - FH_RT_FADE_RATE, timeDelta) : 1.0f);
        owner->known = 1;
    }
    return sun * (1.0f - owner->share);
}

float fhRtLightShare(const GameObject* obj)
{
    int i;
    for (i = 0; i < FH_VK_PROBE_LIMIT; i++)
    {
        if (fhRtOwnerAlive(&sOwners[i]) && sOwners[i].object == obj)
            return sOwners[i].share;
    }
    return -1.0f;
}
