#include "foxhollow_compat.h"
#include "foxhollow_audit.h"
#include "foxhollow_config.h"
#include "foxhollow_rt.h"
#include "foxhollow_rt_internal.h"
#include "foxhollow_vk.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <dolphin/gx.h>
#include <dolphin/math.h>

#include "game/objects/object.h"
#include "main/dll/dll_02B1_cmbsrc.h"
#include "main/frustum.h"
#include "main/frame_timing.h"
#include "main/map_block.h"
#include "main/map_texture_state.h"
#include "main/model_light.h"
#include "main/rcp_dolphin.h"
#include "main/shader.h"
#include "main/sky.h"
#include "main/texture.h"

#define FH_RT_LAYER_COUNT 5
#define FH_RT_GRID_SIZE 16
#define FH_RT_SKIP_SHADER_FLAGS 0xE0022402u
#define FH_RT_ALPHA_TEST_FLAGS 0x480u
#define FH_RT_SURFACE_LIMIT 1024
#define FH_RT_REFLECTIVE_FLAG 0x100u
#define FH_RT_UNREFLECTIVE_FLAGS 0xE0022082u
#define FH_RT_FIXED_COLOR_FLAGS 0x1801u
#define FH_RT_LAMPLIT_FLAG 0x40000u
#define FH_RT_CLOUDED_FLAG 0x20u
#define FH_RT_LAYER_LIMIT 2
#define FH_RT_OVERRIDE_COUNT 80
#define FH_RT_DEBUG_REFLECTION_MATCH 14
#define FH_RT_LAYER_TYPE_MASK 0x7fu
#define FH_RT_NO_SCROLL 0xff
#define FH_RT_SCROLL_SCALE (1.0f / 1048576.0f)
#define FH_RT_CLOUD_SCALE 0.0005f

#define FH_RT_MATERIAL_MODULATED 1
#define FH_RT_MATERIAL_BLENDED 2
#define FH_RT_MATERIAL_UNLIT 3
#define FH_RT_MATERIAL_INDOOR 4
#define FH_RT_FIXED_LIGHT_FLAG 0x1u
#define FH_RT_LAYERED_FLAGS 0x1800u
#define FH_RT_GAME_LIGHT_LIMIT 50
#define FH_RT_EXTRA_LIGHT_LIMIT 24
#define FH_RT_EXTRA_LIGHT_RESERVE 10
#define FH_RT_CMBSRC_DLL 689
#define FH_RT_SKY_SHEET_AREA 51200.0f
#define FH_RT_WATER_FLAG 0x80000000u
#define FH_RT_FRUSTUM_PLANES 5
#define FH_RT_LIT_BLENDED 2
#define FH_RT_LIT_NONE 3
#define FH_RT_CLEARANCE_MINIMUM 12.0f
#define FH_RT_CLEARANCE_MAXIMUM 60.0f
#define FH_RT_SHADOW_GROWTH 4.0f
#define FH_RT_UNLIT_FLAGS 0x80020000u
#define FH_RT_NO_LIGHT_FLAG 0x80000u
#define FH_RT_BLOCK_LIGHT_LIMIT 2

extern const f32 gMapBlockWorldSize;
extern u8 gMapBlockCount;
extern GXColor gFogColor;
extern f32 gFogStartZ;
extern f32 gFogEndZ;
extern f32 playerMapOffsetX;
extern f32 playerMapOffsetZ;
extern ModelLightStruct* gModelLightList[FH_RT_GAME_LIGHT_LIMIT];
extern u8 gModelLightCount;
extern GXColor gHeatEffectColor;
extern f32 gHeatEffectScale;
f32* Camera_GetViewMatrix(void);
f32* Camera_GetProjectionMatrix(void);
void lightmapDrawQueuedGrass(void);
void getNewShadowCausticTexture(Texture** texture);
void getNewShadowHeatHazeTexture(Texture** texture);
void newshadows_getReflectionScrollOffsets(f32* outScrollX, f32* outScrollY);

typedef struct FhRtBits {
    const u8* data;
    u32 position;
    u32 size;
} FhRtBits;

typedef struct FhRtExtraLight {
    void* owner;
    ModelLightStruct* light;
} FhRtExtraLight;

typedef struct FhRtTriangles {
    f32* data;
    f32* uvs[FH_RT_LAYER_LIMIT];
    u32* colors;
    u32 count;
    u32 capacity;
} FhRtTriangles;

static FhRtExtraLight sExtraLights[FH_RT_EXTRA_LIGHT_LIMIT];
static int sTerrainLightsActive;
static int sLightsPending;
static int sTerrainDrawing;
static int sReflectionsDrawn;
static int sWaterDrawn;
static f32 sFlickerTime;
static FhVkSky sSky;
static FhVkLight sLights[FH_RT_GAME_LIGHT_LIMIT];
static const GameObject* sLightOwners[FH_RT_GAME_LIGHT_LIMIT];
static u32 sLightCount;

static int fhRtIsTorch(const ModelLightStruct* light);

static u32 fhRtReadBits(FhRtBits* bits, u32 count)
{
    u32 value = 0;
    u32 i;
    for (i = 0; i < count; i++, bits->position++)
    {
        if (bits->position < bits->size)
            value |= (u32)((bits->data[bits->position >> 3] >> (bits->position & 7)) & 1) << i;
    }
    return value;
}

static u32 fhRtReadColor(const MapBlockData* block, u32 index)
{
    const u16* colors = (const u16*)block->vertexColors;
    u32 color;
    if (colors == NULL || index >= block->colorCount)
        return 0xffffffffu;
    color = colors[index];
    return (color >> 12) * 0x11u | (color >> 8 & 15) * 0x1100u | (color >> 4 & 15) * 0x110000u |
           (color & 15) * 0x11000000u;
}

static int fhRtIsReflective(u32 flags)
{
    return (flags & FH_RT_REFLECTIVE_FLAG) != 0 && (flags & FH_RT_UNREFLECTIVE_FLAGS) == 0;
}

static void fhRtAddTriangle(FhRtTriangles* out, const MapBlockData* block, f32 scale, const u16* indices,
                            f32 uvScale, u16 (*uvIndices)[3], const u16* colorIndices)
{
    const s16* vertices = (const s16*)block->vertices;
    const s16* texCoords = (const s16*)block->vertexTexCoords;
    f32* dst;
    int corner;
    int axis;
    int layer;

    for (corner = 0; corner < 3; corner++)
    {
        if (indices[corner] >= block->vertexCount)
            return;
    }
    if (out->count == out->capacity)
    {
        u32 capacity = out->capacity == 0 ? 1024 : out->capacity * 2;
        f32* data = realloc(out->data, capacity * 9 * sizeof(f32));
        u32* colors;
        if (data == NULL)
            return;
        out->data = data;
        for (layer = 0; layer < FH_RT_LAYER_LIMIT; layer++)
        {
            f32* uvs = realloc(out->uvs[layer], capacity * 6 * sizeof(f32));
            if (uvs == NULL)
                return;
            out->uvs[layer] = uvs;
        }
        colors = realloc(out->colors, capacity * 3 * sizeof(u32));
        if (colors == NULL)
            return;
        out->colors = colors;
        out->capacity = capacity;
    }
    dst = out->data + out->count * 9;
    for (corner = 0; corner < 3; corner++)
    {
        for (axis = 0; axis < 3; axis++)
            *dst++ = (f32)vertices[indices[corner] * 3 + axis] * scale;
    }
    for (corner = 0; corner < 3; corner++)
        out->colors[out->count * 3 + corner] = fhRtReadColor(block, colorIndices[corner]);
    for (corner = 0; corner < 3 * FH_RT_LAYER_LIMIT; corner++)
    {
        const u16 index = uvIndices[corner / 3][corner % 3];
        const int valid = texCoords != NULL && index < block->texCoordCount;
        for (axis = 0; axis < 2; axis++)
            out->uvs[corner / 3][out->count * 6 + corner % 3 * 2 + axis] =
                valid ? (f32)texCoords[index * 2 + axis] * uvScale : 0.0f;
    }
    out->count++;
}

static int fhRtIsSkySheet(const f32* p)
{
    const f32 area = (p[5] - p[2]) * (p[6] - p[0]) - (p[3] - p[0]) * (p[8] - p[2]);
    return p[1] == p[4] && p[1] == p[7] && area >= FH_RT_SKY_SHEET_AREA;
}

static u16 fhRtReadIndex(const u8* vertex, int wide)
{
    return wide ? fhReadBE16(vertex) : vertex[0];
}

static void fhRtReadDisplayList(FhRtTriangles* out, const MapBlockData* block, const u8* data, u32 size, int wide,
                                u32 stride, u32 uvOffset, u32 layers, int uvWide, int colorWide, u32 part)
{
    static const f32 uvScales[8] = {1.0f / 128.0f, 1.0f,          1.0f,           1.0f / 1024.0f,
                                    1.0f / 128.0f, 1.0f / 256.0f, 1.0f / 1024.0f, 1.0f / 1024.0f};
    static const f32 scales[8] = {1.0f,         1.0f / 4.0f, 0.0f,          1.0f / 256.0f,
                                  0.0f,         1.0f / 8.0f, 1.0f / 256.0f, 1.0f};
    u32 offset = 0;

    while (offset < size)
    {
        u8 command = data[offset++];
        u32 primitive = command & 0xf8;
        f32 scale = scales[command & 7];
        const u8* vertices;
        u32 count;
        u32 i;

        if (command == 0)
            continue;
        if (primitive < GX_QUADS || primitive > GX_POINTS || offset + 2 > size)
            return;
        count = fhReadBE16(data + offset);
        offset += 2;
        if (count * stride > size - offset || scale == 0.0f)
            return;
        vertices = data + offset;
        offset += count * stride;
        for (i = 2; i < count; i++)
        {
            u16 indices[3];
            u16 uvIndices[FH_RT_LAYER_LIMIT][3];
            u32 layer;
            u16 colorIndices[3];
            const u32 colorOffset = 1 + (u32)wide;
            u32 a;
            u32 b;
            if (primitive == GX_TRIANGLES)
            {
                if (i % 3 != 2)
                    continue;
                a = i - 2;
                b = i - 1;
            }
            else if (primitive == GX_TRIANGLESTRIP)
            {
                const u32 swap = i & 1;
                a = i - 2 + swap;
                b = i - 1 - swap;
            }
            else if (primitive == GX_TRIANGLEFAN)
            {
                a = 0;
                b = i - 1;
            }
            else if (primitive == GX_QUADS)
            {
                if ((i & 3) < 2)
                    continue;
                a = i & ~3u;
                b = i - 1;
            }
            else
            {
                break;
            }
            indices[0] = fhRtReadIndex(vertices + a * stride, wide);
            indices[1] = fhRtReadIndex(vertices + b * stride, wide);
            indices[2] = fhRtReadIndex(vertices + i * stride, wide);
            memset(uvIndices, 0xff, sizeof(uvIndices));
            for (layer = 0; uvOffset != 0 && layer < layers && layer < FH_RT_LAYER_LIMIT; layer++)
            {
                const u8* uv = vertices + uvOffset + layer * (1 + (u32)uvWide);
                uvIndices[layer][0] = fhRtReadIndex(uv + a * stride, uvWide);
                uvIndices[layer][1] = fhRtReadIndex(uv + b * stride, uvWide);
                uvIndices[layer][2] = fhRtReadIndex(uv + i * stride, uvWide);
            }
            colorIndices[0] = fhRtReadIndex(vertices + a * stride + colorOffset, colorWide);
            colorIndices[1] = fhRtReadIndex(vertices + b * stride + colorOffset, colorWide);
            colorIndices[2] = fhRtReadIndex(vertices + i * stride + colorOffset, colorWide);
            fhRtAddTriangle(out, block, scale, indices, uvScales[command & 7], uvIndices, colorIndices);
            if (part != FH_VK_WATER && out->count != 0 &&
                fhRtIsSkySheet(&out->data[(out->count - 1) * 9]) != (part == FH_VK_SHEET))
                out->count--;
        }
    }
}

static u32 fhRtMaterial(u32 flags)
{
    if ((flags & 0x80000) != 0)
        return FH_RT_MATERIAL_UNLIT;
    if ((flags & 0x800) != 0)
        return FH_RT_MATERIAL_MODULATED;
    if ((flags & 0x1000) != 0)
        return FH_RT_MATERIAL_BLENDED;
    return (flags & FH_RT_FIXED_LIGHT_FLAG) != 0 ? FH_RT_MATERIAL_INDOOR : 0;
}

static u32 fhRtLit(u32 flags)
{
    const u32 material = fhRtMaterial(flags);
    if (material == FH_RT_MATERIAL_INDOOR || material == 0)
        return (flags & FH_RT_SKIP_SHADER_FLAGS) != 0 ? FH_RT_LIT_BLENDED : 0;
    return material;
}

FhVkTexture fhRtReadTexture(const Texture* texture)
{
    FhVkTexture out = {NULL, 0, 0, 0, 0, 0};
    if (texture != NULL)
    {
        out.data = (const u8*)texture + sizeof(Texture) + texture->imageOffset;
        out.width = texture->width;
        out.height = texture->height;
        out.format = texture->format;
        out.wrapS = texture->wrapS;
        out.wrapT = texture->wrapT;
    }
    return out;
}

static FhVkLayer fhRtReadLayer(const ShaderLayer* layer)
{
    FhVkLayer out = {{NULL, 0, 0, 0, 0, 0}, {0.0f, 0.0f}};
    Texture* texture = layer->texture;
    int i;
    for (i = 0; texture != NULL && layer->materialId != 0 && i < FH_RT_OVERRIDE_COUNT; i++)
    {
        const MapTextureOverride* override = &gMapTextureOverrides[i];
        if (override->refCount > 0 && override->texture == texture && override->type == layer->materialId)
        {
            texture = textureGetAnimationFrame(texture, override->frame);
            break;
        }
    }
    out.texture = fhRtReadTexture(texture);
    if (layer->scrollMtx != FH_RT_NO_SCROLL)
    {
        out.scroll[0] = gMapTextureScrolls[layer->scrollMtx].offsetX * FH_RT_SCROLL_SCALE;
        out.scroll[1] = gMapTextureScrolls[layer->scrollMtx].offsetY * FH_RT_SCROLL_SCALE;
    }
    return out;
}

static void fhRtReadLayers(const void* source, FhVkSurface* surface)
{
    const Shader* shader = source;
    int i;
    for (i = 0; i < FH_RT_LAYER_LIMIT && i < shader->layerCount; i++)
        surface->layers[i] = fhRtReadLayer(&shader->layers[i]);
}

static void fhRtAddSurface(FhVkSurface* surfaces, u32* count, const Shader* shader, const MapBlockBoundsRec* bounds,
                           u32 first, u32 triangles)
{
    FhVkSurface* last = *count == 0 ? NULL : &surfaces[*count - 1];
    FhVkSurface surface;
    int i;

    if (triangles == 0)
        return;
    memset(&surface, 0, sizeof(surface));
    fhRtReadLayers(shader, &surface);
    if (shader->layerCount == FH_RT_LAYER_LIMIT && shader->layers[1].texture != NULL)
        surface.blend = shader->layers[1].typeBits & FH_RT_LAYER_TYPE_MASK;
    for (i = 0; i < FH_RT_LAYER_LIMIT && i < shader->layerCount; i++)
    {
        if (shader->layers[i].materialId != 0 || shader->layers[i].scrollMtx != FH_RT_NO_SCROLL)
            surface.animated = shader;
    }
    surface.alphaTest = (shader->flags & FH_RT_ALPHA_TEST_FLAGS) == SHADER_FLAG_ALPHA_TEST_OPAQUE;
    surface.indoor = fhRtMaterial(shader->flags) == FH_RT_MATERIAL_INDOOR;
    surface.lit = fhRtLit(shader->flags);
    surface.shaderFlags = shader->flags;
    surface.low[0] = (f32)(bounds->minX >> 3);
    surface.low[1] = (f32)(bounds->minY >> 3);
    surface.low[2] = (f32)(bounds->minZ >> 3);
    surface.high[0] = (f32)(bounds->maxX >> 3);
    surface.high[1] = (f32)(bounds->maxY >> 3);
    surface.high[2] = (f32)(bounds->maxZ >> 3);
    surface.lamplit = (shader->flags & FH_RT_LAMPLIT_FLAG) != 0;
    surface.fixedColor = !surface.lamplit && (shader->flags & FH_RT_FIXED_COLOR_FLAGS) != 0;
    surface.reflective = fhRtIsReflective(shader->flags);
    surface.clouded = (shader->flags & FH_RT_CLOUDED_FLAG) != 0;
    if (last != NULL)
    {
        surface.firstTriangle = last->firstTriangle;
        surface.triangleCount = last->triangleCount;
        if (*count == FH_RT_SURFACE_LIMIT || memcmp(&surface, last, sizeof(surface)) == 0)
        {
            last->triangleCount += triangles;
            return;
        }
    }
    surface.firstTriangle = first;
    surface.triangleCount = triangles;
    memcpy(&surfaces[(*count)++], &surface, sizeof(surface));
}

static void fhRtLoadPart(const MapBlockData* block, u32 part)
{
    static FhVkSurface surfaces[FH_RT_SURFACE_LIMIT];
    const u32 skipFlags = FH_RT_SKIP_SHADER_FLAGS & ~(u32)SHADER_FLAG_ALPHA_TEST_OPAQUE;
    u32 surfaceCount = 0;
    u32 uvOffset = 0;
    u32 layers = 0;
    int uvWide = 0;
    int colorsWide = 0;
    FhRtTriangles triangles = {NULL, {NULL, NULL}, NULL, 0, 0};
    FhRtBits bits;
    const Shader* shader = NULL;
    int wide = 0;
    u32 stride = 0;
    int done = 0;

    bits.data = part == FH_VK_WATER ? block->renderInstrsWater : block->renderInstrsMain;
    bits.position = 0;
    bits.size = bits.data == NULL ? 0
                                  : (u32)(part == FH_VK_WATER ? block->nRenderInstrsWater : block->nRenderInstrsMain) *
                                        8;
    while (!done && bits.position < bits.size)
    {
        u32 i;
        switch (fhRtReadBits(&bits, 4))
        {
        case 1:
            i = fhRtReadBits(&bits, 6);
            shader = i < block->shaderCount ? &block->shaders[i] : NULL;
            break;
        case 2:
            i = fhRtReadBits(&bits, 8);
            if (i < block->displayListCount && stride != 0 && shader != NULL &&
                (part == FH_VK_WATER ? (shader->flags & FH_RT_WATER_FLAG) != 0 : (shader->flags & skipFlags) == 0))
            {
                const MapBlockBoundsRec* list = &block->displayLists[i];
                const u32 first = triangles.count;
                fhRtReadDisplayList(&triangles, block, list->dlist, list->dlistSize, wide, stride,
                                    uvOffset, layers, uvWide, colorsWide, part);
                fhRtAddSurface(surfaces, &surfaceCount, shader, list, first, triangles.count - first);
            }
            break;
        case 3:
        {
            u32 textures = 1;
            u32 textureWide;
            u32 colorWide;
            wide = (int)fhRtReadBits(&bits, 1);
            colorWide = fhRtReadBits(&bits, 1);
            textureWide = fhRtReadBits(&bits, 1);
            if (shader != NULL && (shader->flags & 0x80000000u) == 0)
                textures = shader->layerCount;
            uvOffset = 1 + (u32)wide + 1 + colorWide;
            uvWide = (int)textureWide;
            colorsWide = (int)colorWide;
            layers = textures;
            stride = uvOffset + textures * (1 + textureWide);
            if (textures == 0)
                uvOffset = 0;
            break;
        }
        case 4:
            i = fhRtReadBits(&bits, 4);
            bits.position += i * 8;
            break;
        case 5:
            done = 1;
            break;
        default:
            break;
        }
    }
    const FhVkTriangles terrain = {
        triangles.data, {triangles.uvs[0], triangles.uvs[1]}, triangles.colors, surfaces, surfaceCount};
    fhVkSceneAddBlock(block, part, &terrain);
    free(triangles.uvs[0]);
    free(triangles.uvs[1]);
    free(triangles.colors);
    free(triangles.data);
}

static void fhRtLoadBlock(const MapBlockData* block)
{
    u32 part;
    for (part = 0; part < FH_VK_PART_COUNT; part++)
        fhRtLoadPart(block, part);
}

static const MapBlockData* fhRtReadCell(int layer, int cell)
{
    const s8* table = gMapBlockLayerTables[layer];
    const int index = table == NULL ? -1 : table[cell];
    return index < 0 || index >= gMapBlockCount ? NULL : gMapBlocks[index];
}

static int fhRtWaterInView(void)
{
    int cell;
    for (cell = 0; cell < FH_RT_LAYER_COUNT * FH_RT_GRID_SIZE * FH_RT_GRID_SIZE; cell++)
    {
        const int place = cell % (FH_RT_GRID_SIZE * FH_RT_GRID_SIZE);
        const MapBlockData* block = fhRtReadCell(cell / (FH_RT_GRID_SIZE * FH_RT_GRID_SIZE), place);
        const f32 x = gMapBlockWorldSize * (f32)(place % FH_RT_GRID_SIZE);
        const f32 z = gMapBlockWorldSize * (f32)(place / FH_RT_GRID_SIZE);
        f32 low[3];
        f32 high[3];
        int i;
        if (block == NULL)
            continue;
        if (!fhVkSceneHasBlock(block))
            fhRtLoadBlock(block);
        if (!fhVkSceneWaterBounds(block, low, high))
            continue;
        for (i = 0; i < FH_RT_FRUSTUM_PLANES; i++)
        {
            const FrustumPlane* plane = &gViewFrustumPlanes[i];
            const f32 distance = plane->normalX * (x + (plane->normalX > 0.0f ? high[0] : low[0])) +
                                 plane->normalY * ((f32)block->collisionYOffset +
                                                   (plane->normalY > 0.0f ? high[1] : low[1])) +
                                 plane->normalZ * (z + (plane->normalZ > 0.0f ? high[2] : low[2])) + plane->distance;
            if (distance < 0.0f)
                break;
        }
        if (i == FH_RT_FRUSTUM_PLANES)
            return 1;
    }
    return 0;
}

static void fhRtReadSurfaceLight(const ModelLightStruct* light, FhVkSurfaceLight* out)
{
    int axis;
    out->position[0] = light->worldX - playerMapOffsetX;
    out->position[1] = light->worldY;
    out->position[2] = light->worldZ - playerMapOffsetZ;
    for (axis = 0; axis < 3; axis++)
        out->color[axis] = light->diffuseColor[axis] / 255.0f;
    out->attenuation[0] = light->attenuationK0;
    out->attenuation[1] = light->attenuationK1;
    out->attenuation[2] = light->attenuationK2;
    out->range = light->attenuationFar;
    out->reach = 1.0f;
}

static void fhRtFindTracedLights(const f32* low, const f32* high, FhVkSurfaceLights* out)
{
    f32 scores[FH_VK_SURFACE_LIGHT_LIMIT];
    int i;
    for (i = 0; i < gModelLightCount && i < FH_RT_GAME_LIGHT_LIMIT; i++)
    {
        const ModelLightStruct* light = gModelLightList[i];
        FhVkSurfaceLight candidate;
        f32 distance = 0.0f;
        f32 score;
        u32 slot;
        int axis;
        if (!fhRtIsLit(light))
            continue;
        fhRtReadSurfaceLight(light, &candidate);
        candidate.reach = fhRtIsTorch(light) ? fhConfigRtTorchRange() : 1.0f;
        for (axis = 0; axis < 3; axis++)
        {
            const f32 position = candidate.position[axis];
            const f32 gap = position < low[axis]    ? low[axis] - position
                            : position > high[axis] ? position - high[axis]
                                                    : 0.0f;
            distance += gap * gap;
            candidate.color[axis] *= fhConfigRtLightBrightness();
        }
        distance = sqrtf(distance);
        if (distance >= candidate.range * candidate.reach)
            continue;
        score = 1.0f - distance / (candidate.range * candidate.reach);
        for (slot = out->count; slot > 0 && scores[slot - 1] < score; slot--)
        {
            if (slot < FH_VK_SURFACE_LIGHT_LIMIT)
            {
                scores[slot] = scores[slot - 1];
                out->lights[slot] = out->lights[slot - 1];
            }
        }
        if (slot == FH_VK_SURFACE_LIGHT_LIMIT)
            continue;
        scores[slot] = score;
        out->lights[slot] = candidate;
        if (out->count < FH_VK_SURFACE_LIGHT_LIMIT)
            out->count++;
    }
}

static void fhRtLightSurface(const FhVkSurface* surface, const float* offset, FhVkSurfaceLights* out)
{
    ModelLightStruct* lights[FH_RT_BLOCK_LIGHT_LIMIT];
    const u32 flags = surface->shaderFlags;
    f32 low[3];
    f32 high[3];
    int count = 0;
    int i;
    if ((flags & FH_RT_UNLIT_FLAGS) != 0)
        return;
    for (i = 0; i < 3; i++)
    {
        low[i] = surface->low[i] + offset[i];
        high[i] = surface->high[i] + offset[i];
    }
    if (sLightsPending && (flags & (FH_RT_LAYERED_FLAGS | FH_RT_SKIP_SHADER_FLAGS)) == 0)
    {
        out->kind = FH_VK_LIT_TRACED;
        fhRtFindTracedLights(low, high, out);
        return;
    }
    out->kind = (flags & 0x800) != 0    ? FH_VK_LIT_MODULATED
                : (flags & 0x1000) != 0 ? FH_VK_LIT_BLENDED
                                        : FH_VK_LIT_ADDED;
    if ((flags & FH_RT_NO_LIGHT_FLAG) == 0)
    {
        sTerrainLightsActive = sLightsPending;
        modelLightStruct_selectBrightestAabbLights(low[0] + playerMapOffsetX, low[1], low[2] + playerMapOffsetZ,
                                                   high[0] + playerMapOffsetX, high[1], high[2] + playerMapOffsetZ,
                                                   lights, FH_RT_BLOCK_LIGHT_LIMIT, &count);
        sTerrainLightsActive = 0;
    }
    out->count = (u32)count;
    for (i = 0; i < count; i++)
        fhRtReadSurfaceLight(lights[i], &out->lights[i]);
}

static void fhRtAddTerrain(void)
{
    int layer;
    int cell;

    for (layer = 0; layer < FH_RT_LAYER_COUNT; layer++)
    {
        for (cell = 0; cell < FH_RT_GRID_SIZE * FH_RT_GRID_SIZE; cell++)
        {
            const MapBlockData* block = fhRtReadCell(layer, cell);
            if (block == NULL)
                continue;
            if (!fhVkSceneHasBlock(block))
                fhRtLoadBlock(block);
            fhVkSceneAddInstance(block, gMapBlockWorldSize * (f32)(cell % FH_RT_GRID_SIZE),
                                 (f32)block->collisionYOffset, gMapBlockWorldSize * (f32)(cell / FH_RT_GRID_SIZE));
        }
    }
}

static void fhRtReadView(FhRtView* view)
{
    memcpy(view->view, Camera_GetViewMatrix(), sizeof(view->view));
    memcpy(view->projection, Camera_GetProjectionMatrix(), sizeof(view->projection));
    view->fogColor[0] = gFogColor.r / 255.0f;
    view->fogColor[1] = gFogColor.g / 255.0f;
    view->fogColor[2] = gFogColor.b / 255.0f;
    view->fogStart = gFogStartZ;
    view->fogEnd = gFogEndZ;
}

void fhRtRenderSceneShadows(void)
{
    FhRtView view;
    s32 mapType;
    int outdoors;
    const int shadows = fhRtShadows();
    const int lights = sLightCount != 0 ? 1 : fhRtLights() && fhVkSceneLava() ? -1 : 0;
    sLightCount = 0;
    fhRtSetSunShadowScale(1.0f);
    fhRtSetLightsDrawn(0);
    if (!shadows && !lights && !fhRtAmbient() && !fhRtReflectionsDrawn() && !fhRtWaterDrawn())
    {
        fhVkSceneFrame();
        return;
    }
    mapType = getCurMapType();
    lightmapDrawQueuedGrass();
    fhRtReadView(&view);
    outdoors = mapType != MAPTYPE_SUBMAP && mapType != MAPTYPE_SUBMAP_UNUSED;
    fhRtDrawMasks(&view, outdoors, shadows, lights);
}

void fhRtBeginSky(void)
{
    memset(&sSky, 0, sizeof(sSky));
    fhVkSceneBeginSky();
}

void fhRtSetSkyTint(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    sSky.tint[0] = red / 255.0f;
    sSky.tint[1] = green / 255.0f;
    sSky.tint[2] = blue / 255.0f;
    sSky.tint[3] = alpha / 255.0f;
}

void fhRtSetSkyGradient(const Texture* texture)
{
    sSky.gradient = fhRtReadTexture(texture);
}

void fhRtEndSky(const Texture* clouds, float cloudOffsetX, float cloudOffsetZ)
{
    fhVkSceneEndSky(Camera_GetViewMatrix());
    sSky.clouds = fhRtReadTexture(clouds);
    sSky.cloudOffset[0] = FH_RT_CLOUD_SCALE * playerMapOffsetX + cloudOffsetX;
    sSky.cloudOffset[1] = FH_RT_CLOUD_SCALE * playerMapOffsetZ + cloudOffsetZ;
    fhVkSceneSetSky(&sSky);
}

void fhRtBeginTerrain(void)
{
    fhAuditBeginScene();
    fhRtUpdateToggles();
    fhVkSceneUse(fhConfigRtHardware() && (fhConfigRtShadows() || fhConfigRtLights() || fhConfigRtAmbient() ||
                                          fhConfigRtReflections() || fhConfigRtWater()));
    sTerrainDrawing = 1;
    sReflectionsDrawn = fhRtReflections() && fhConfigRtDebug() == FH_RT_DEBUG_REFLECTION_MATCH;
    fhRtCaptureSky();
    sFlickerTime = fmodf(sFlickerTime + timeDelta * 0.02f, 6283.1853f);
    sLightsPending = fhRtLights();
    sLightCount = 0;
    sTerrainLightsActive = sLightsPending;
}

void fhRtEndTerrain(void)
{
    sTerrainDrawing = 0;
    sTerrainLightsActive = 0;
}

static void fhRtSetHeat(void)
{
    FhVkHeat heat;
    Texture* haze;
    Texture* noise;
    f32 across;
    f32 up;
    f32 size;
    getNewShadowHeatHazeTexture(&haze);
    getNewShadowCausticTexture(&noise);
    newshadows_getReflectionScrollOffsets(&across, &up);
    heat.haze = fhRtReadTexture(haze);
    heat.noise = fhRtReadTexture(noise);
    mathSinCosf(3.142f * across, &heat.turns[1], &heat.turns[0]);
    size = (0.125f * mathCosf(3.142f * up) + 0.75f) * gHeatEffectScale * 0.25f;
    heat.turns[0] *= size;
    heat.turns[1] *= size;
    mathSinCosf(3.142f * -up, &heat.turns[3], &heat.turns[2]);
    size = (0.125f * mathCosf(3.142f * across) + 0.75f) * gHeatEffectScale * 0.25f;
    heat.turns[2] *= size;
    heat.turns[3] *= size;
    heat.rise = 0.125f * up;
    heat.drift = 0.0625f * across;
    heat.glow = floorf(64.0f * (0.5f * mathCosf(3.142f * across) + 0.5f)) / 255.0f;
    heat.cut = gHeatEffectColor.a / 255.0f;
    fhVkSceneSetHeat(&heat);
}

void fhRtBeginObjects(void)
{
    sWaterDrawn = fhRtWater() && fhRtWaterInView();
    if (sWaterDrawn)
    {
        FhVkWater water;
        Texture* waves;
        getNewShadowCausticTexture(&waves);
        water.waves = fhRtReadTexture(waves);
        newshadows_getReflectionScrollOffsets(&water.scroll[0], &water.scroll[1]);
        water.strength = fhConfigRtWaterRipples();
        fhVkSceneSetWater(&water);
    }
    if (fhRtReflections() && fhRtHullInView())
        sReflectionsDrawn = 1;
    if (sReflectionsDrawn || sWaterDrawn || fhAuditShading())
        fhRtSetHeat();
    if (sReflectionsDrawn || sWaterDrawn || fhRtAmbient() || fhRtShadows() || sLightsPending || fhVkSceneForced())
        fhVkSceneBegin(Camera_GetViewMatrix(), Camera_GetProjectionMatrix(),
                       sReflectionsDrawn || sWaterDrawn || fhAuditShading(), fhRtShadows() || sLightsPending,
                       fhRtEnclosed());
}

void fhRtEndObjects(void)
{
    fhVkSceneEnd();
    if (fhVkSceneActive())
    {
        u8 red;
        u8 green;
        u8 blue;
        objGetSunColor(0, &red, &green, &blue);
        fhVkSceneSetTerrainColor(red / 255.0f, green / 255.0f, blue / 255.0f);
        fhVkSceneAnimate(fhRtReadLayers);
        fhVkSceneLightTerrain(fhRtLightSurface);
        fhRtAddTerrain();
        fhRtCaptureEffects();
    }
}

int fhRtReplacesReflection(uint32_t shaderFlags)
{
    return fhRtReflections() && fhRtIsReflective(shaderFlags);
}

void fhRtMarkReflection(uint32_t shaderFlags)
{
    if (sTerrainDrawing && fhRtReplacesReflection(shaderFlags))
        sReflectionsDrawn = 1;
}

int fhRtReflectionsDrawn(void)
{
    return sReflectionsDrawn;
}

int fhRtWaterDrawn(void)
{
    return sWaterDrawn;
}

int fhRtReplacesTerrainLights(uint32_t shaderFlags)
{
    return sTerrainLightsActive && (shaderFlags & (FH_RT_LAYERED_FLAGS | FH_RT_SKIP_SHADER_FLAGS)) == 0;
}

int fhRtTerrainUsesAllLights(void)
{
    return sTerrainLightsActive;
}

static int fhRtIsTorch(const ModelLightStruct* light)
{
    const GameObject* owner = light->owner;
    return owner != NULL && owner->anim.modelInstance != NULL && owner->anim.modelInstance->dllId == FH_RT_CMBSRC_DLL &&
           owner->anim.romDefNo != CMBSRC_SEQ_THUSTER_SOURCE;
}

int fhRtIsLit(const ModelLightStruct* light)
{
    return light->enabled != 0 && light->lightKind == MODEL_LIGHT_KIND_POINT && light->transformMode == 0 &&
           light->attenuationFar > 0.0f &&
           (light->diffuseColor[0] | light->diffuseColor[1] | light->diffuseColor[2]) != 0;
}

static const GameObject* fhRtLightOwner(const ModelLightStruct* light)
{
    const GameObject* owner = light->owner;
    int i;
    for (i = 0; owner == NULL && i < FH_RT_EXTRA_LIGHT_LIMIT; i++)
    {
        if (sExtraLights[i].owner != NULL && sExtraLights[i].light == light)
            owner = sExtraLights[i].owner;
    }
    return owner;
}

static f32 fhRtLightClearance(const GameObject* owner)
{
    f32 clearance;
    if (owner == NULL)
        return -FH_RT_CLEARANCE_MINIMUM;
    clearance = fhRtObjectRadius(owner);
    if (clearance < FH_RT_CLEARANCE_MINIMUM)
        return FH_RT_CLEARANCE_MINIMUM;
    return clearance > FH_RT_CLEARANCE_MAXIMUM ? FH_RT_CLEARANCE_MAXIMUM : clearance;
}

int fhRtGatherLights(void)
{
    static const f32 still[3] = {0.0f, 0.0f, 0.0f};
    int i;
    sLightCount = 0;
    if (!sLightsPending)
        return 0;
    for (i = 0; i < gModelLightCount && i < FH_RT_GAME_LIGHT_LIMIT; i++)
    {
        const ModelLightStruct* light = gModelLightList[i];
        FhVkLight* out = &sLights[sLightCount];
        const GameObject* owner;
        int axis;
        if (!fhRtIsLit(light))
            continue;
        owner = fhRtLightOwner(light);
        out->position[0] = light->worldX - playerMapOffsetX;
        out->position[1] = light->worldY;
        out->position[2] = light->worldZ - playerMapOffsetZ;
        out->range = light->attenuationFar;
        for (axis = 0; axis < 3; axis++)
            out->color[axis] = light->diffuseColor[axis] / 255.0f;
        out->attenuation[0] = light->attenuationK0;
        out->attenuation[1] = light->attenuationK1;
        out->attenuation[2] = light->attenuationK2;
        out->reach = fhRtIsTorch(light) ? fhConfigRtTorchRange() : 1.0f;
        out->radius = fhRtIsTorch(light) ? fhConfigRtTorchSize() : 0.0f;
        out->clearance = fhRtLightClearance(owner);
        sLightOwners[sLightCount] = owner;
        if (owner != NULL)
            fhRtMarkLamp(owner);
        if (fhRtSweepReachesView(out->position[0], out->position[1], out->position[2], out->range * out->reach, still,
                                 0.0f))
            sLightCount++;
    }
    return (int)sLightCount;
}

int fhRtLightReachesView(float x, float y, float z, float radius)
{
    u32 i;
    for (i = 0; i < sLightCount; i++)
    {
        const FhVkLight* light = &sLights[i];
        const f32 range = light->range * light->reach;
        f32 away[3];
        f32 distance;
        f32 growth;
        away[0] = light->position[0] - x;
        away[1] = light->position[1] - y;
        away[2] = light->position[2] - z;
        distance = sqrtf(away[0] * away[0] + away[1] * away[1] + away[2] * away[2]);
        if (distance >= range + radius)
            continue;
        if (distance < 1.0f)
            distance = 1.0f;
        away[0] /= distance;
        away[1] /= distance;
        away[2] /= distance;
        growth = range / distance;
        if (growth > FH_RT_SHADOW_GROWTH)
            growth = FH_RT_SHADOW_GROWTH;
        if (fhRtSweepReachesView(x, y, z, radius * (growth > 1.0f ? growth : 1.0f), away,
                                 range > distance ? range - distance : 0.0f))
            return 1;
    }
    return 0;
}

void fhRtFindCarriedLights(const GameObject* obj, const f32* position, f32 height, u32* carried)
{
    u32 i;
    for (i = 0; i < sLightCount; i++)
    {
        const f32 x = sLights[i].position[0] - position[0];
        const f32 y = sLights[i].position[1] - position[1];
        const f32 z = sLights[i].position[2] - position[2];
        const int inside = x * x + z * z < FH_RT_CLEARANCE_MINIMUM * FH_RT_CLEARANCE_MINIMUM && y >= 0.0f && y <= height;
        if (sLightOwners[i] == obj || (sLightOwners[i] == NULL && inside))
            carried[i >> 5] |= 1u << (i & 31);
    }
}

void fhRtRenderSceneLights(void)
{
    if (!sLightsPending)
        return;
    sTerrainLightsActive = 1;
    lightmapDrawQueuedGrass();
    sTerrainLightsActive = 0;
    fhRtGatherLights();
    sLightsPending = 0;
    fhVkSceneSetLights(sLights, sLightCount, fhConfigRtLightBrightness());
    fhRtPlaceProbes();
}

static FhRtExtraLight* fhRtFindExtraLight(const void* owner)
{
    int i;
    for (i = 0; i < FH_RT_EXTRA_LIGHT_LIMIT; i++)
    {
        if (sExtraLights[i].owner == owner)
            return &sExtraLights[i];
    }
    return NULL;
}

void fhRtReleaseExtraLight(void* owner)
{
    FhRtExtraLight* extra = owner == NULL ? NULL : fhRtFindExtraLight(owner);
    if (extra != NULL)
    {
        ModelLightStruct_free(extra->light);
        extra->owner = NULL;
        extra->light = NULL;
    }
}

void fhRtSetExtraLight(void* owner, float x, float y, float z, const float* color, float intensity, float range)
{
    FhRtExtraLight* extra;
    int channel[3];
    int i;

    if (owner == NULL)
        return;
    if (!fhRtLights() || !fhConfigRtExtraLights())
    {
        fhRtReleaseExtraLight(owner);
        return;
    }
    extra = fhRtFindExtraLight(owner);
    if (extra == NULL)
    {
        if (gModelLightCount >= FH_RT_GAME_LIGHT_LIMIT - FH_RT_EXTRA_LIGHT_RESERVE)
            return;
        extra = fhRtFindExtraLight(NULL);
        if (extra == NULL)
            return;
        extra->light = objCreateLight(NULL, 1);
        if (extra->light == NULL)
            return;
        extra->owner = owner;
        modelLightStruct_setLightKind(extra->light, MODEL_LIGHT_KIND_POINT);
        modelLightStruct_setEnabled(extra->light, 1, 0.0f);
    }
    for (i = 0; i < 3; i++)
    {
        f32 value = color[i] * intensity * 255.0f;
        channel[i] = value < 0.0f ? 0 : value > 255.0f ? 255 : (int)value;
    }
    modelLightStruct_setPosition(extra->light, x, y, z);
    modelLightStruct_setDiffuseColor(extra->light, channel[0], channel[1], channel[2], 255);
    modelLightStruct_setSpecularColor(extra->light, channel[0], channel[1], channel[2], 255);
    modelLightStruct_setDistanceAttenuation(extra->light, range * 0.6f, range);
}

float fhRtFlicker(const void* owner)
{
    f32 phase = (f32)(((uintptr_t)owner >> 4) & 0xff);
    return 0.86f + 0.09f * sinf(sFlickerTime * 3.0f + phase) + 0.05f * sinf(sFlickerTime * 7.0f + phase * 1.7f);
}
