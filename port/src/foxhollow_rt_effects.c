#include "foxhollow_compat.h"
#include "foxhollow_rt.h"
#include "foxhollow_rt_internal.h"
#include "foxhollow_vk.h"

#include <math.h>

#include "main/camera.h"
#include "main/dll/dll_000B_dll0b.h"
#include "main/dll_000A_expgfx.h"
#include "main/model_light.h"
#include "main/objprint_render.h"

u32 sfaRandState(void);
void sfaSrand(u32 seed);
extern ModelLightStruct* gModelLightList[];
extern u8 gModelLightCount;
extern f32 playerMapOffsetX;
extern f32 playerMapOffsetZ;

static void fhRtAddGlows(void)
{
    int i;
    for (i = 0; i < gModelLightCount; i++)
    {
        const ModelLightStruct* light = gModelLightList[i];
        FhVkTexture texture;
        f32 position[3];
        f32 color[4];
        int channel;
        position[0] = light->worldX - playerMapOffsetX;
        position[1] = light->worldY;
        position[2] = light->worldZ - playerMapOffsetZ;
        if (light->glowType == 0 || light->enabled == 0 || light->glowTexture == NULL ||
            !fhRtReflectsSphere(position[0], position[1], position[2], light->glowScale * sqrtf(2.0f)))
            continue;
        texture = fhRtReadTexture(light->glowTexture);
        for (channel = 0; channel < 3; channel++)
            color[channel] = light->glowColor[channel] / 255.0f * light->activeIntensity;
        color[3] = light->glowColor[3] / 255.0f;
        fhVkSceneAddGlow(&texture, position, light->glowScale, color);
    }
}

void fhRtCaptureEffects(void)
{
    Camera* camera = Camera_GetCurrent();
    const s16 pitch = camera->pitch;
    const u32 seed = sfaRandState();
    if (!(fhRtReflectionsDrawn() || fhRtWaterDrawn()) || !fhVkSceneBeginEffects())
        return;
    camera->pitch = (s16)-pitch;
    expgfx_captureEffects();
    camera->pitch = pitch;
    dll_0B_captureEffects();
    fhRtAddGlows();
    fhVkSceneEndEffects();
    sfaSrand(seed);
    Camera_ApplyFullViewport();
    objRenderInvalidateStateCache();
}
