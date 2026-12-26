/**********************************************************************************************
*
LIGHT MAP (raylib implementation)
*
Implements light_map.h with a raylib render texture and blend modes: additive while lights are
drawn into it, a doubled multiply when it is laid over the viewport (the map is stored at half scale).
*
**********************************************************************************************/
#include "system/light_map.h"

#include <math.h>
#include "raylib.h"
#include "rlgl.h"         // rlTranslatef: window-pixel coordinates onto the image
#include "system/gfx2d.h" // Gfx2d_SuspendClip / Gfx2d_ResumeClip around the off-screen image
#include "render_image_raylib.h" // RenderImage_Ensure / Draw / Unload

static RenderTexture2D s_target = {0};
static RenderTexture2D s_scratch = {0}; // One shadowed light at a time, added into s_target
static Vector2d s_origin = {0}; // Window-pixel region the image covers
static int s_width = 0;
static int s_height = 0;
static bool s_adding = false; // LightMap_BeginLights has switched to additive blending
static bool s_finished = false; // LightMap_End has finished a map not yet taken by the post-process

// The wall masks of this frame: each a run of points in one shared array (no allocation per frame).
#define LIGHT_MAP_MAX_MASKS 4096       // Walls masked per frame
#define LIGHT_MAP_MAX_MASK_POINTS 16384
typedef struct LightMapMask
{
    int first; // Index of its first point in s_mask_points
    int count;
    unsigned char level; // The light it lays down, encoded (128 = unchanged, 255 = twice as bright)
} LightMapMask;
static LightMapMask s_masks[LIGHT_MAP_MAX_MASKS];
static Vector2d s_mask_points[LIGHT_MAP_MAX_MASK_POINTS];
static int s_mask_count = 0;
static int s_mask_point_count = 0;

// Scale one channel to the map's half scale, rounding to nearest so full white stores as 128 (exactly "unchanged").
static unsigned char EncodeChannel(unsigned char channel)
{
    return (unsigned char)((float)channel * LIGHT_MAP_SCALE + 0.5f);
}

ColourRgba LightMap_Encode(ColourRgba light)
{
    return (ColourRgba){EncodeChannel(light.r), EncodeChannel(light.g), EncodeChannel(light.b), 255};
}

// Draw into `image` in window-pixel coordinates (its top-left is s_origin).
static void BeginImage(RenderTexture2D image)
{
    BeginTextureMode(image);
    rlTranslatef(-(float)s_origin.x, -(float)s_origin.y, 0.0f);
}

void LightMap_BeginShadowedLight(void)
{
    // The light and its shadows are drawn on black in the scratch image (each draw replaces what is under it), so a
    // shadow removes only this light, not the ambient or the other lights already in the map.
    if (s_adding)
    {
        EndBlendMode();
    }
    EndTextureMode();
    BeginImage(s_scratch);
    ClearBackground(BLACK);
}

void LightMap_EndShadowedLight(void)
{
    // Back to the map, adding the scratch image onto it, and stay additive for the next light.
    EndTextureMode();
    BeginImage(s_target);
    BeginBlendMode(BLEND_ADDITIVE);
    RenderImage_Draw(s_scratch, (float)s_origin.x, (float)s_origin.y, (float)s_width, (float)s_height, WHITE);
    s_adding = true;
}

bool LightMap_Begin(Vector2d origin, Vector2d size, ColourRgba ambient)
{
    int width = (int)ceilf(size.x);
    int height = (int)ceilf(size.y);
    if (width < 1 || height < 1)
    {
        return false;
    }
    // The map and the shadowed-light scratch image, each remade only when the viewport size changes.
    if (!RenderImage_Ensure(&s_target, width, height) || !RenderImage_Ensure(&s_scratch, width, height))
    {
        return false;
    }
    s_origin = origin;
    s_width = width;
    s_height = height;

    // The viewport clip is in window pixels, which do not line up with the image, so it is lifted while drawing into it.
    Gfx2d_SuspendClip();
    BeginImage(s_target);
    ClearBackground((Color){ambient.r, ambient.g, ambient.b, 255}); // A clear ignores the translation
    s_adding = false;
    return true;
}

void LightMap_BeginLights(void)
{
    // Lights add up where they overlap (each channel saturates at full brightness).
    BeginBlendMode(BLEND_ADDITIVE);
    s_adding = true;
}

void LightMap_End(void)
{
    if (s_adding)
    {
        EndBlendMode(); // Flushes the lights with additive blending
        s_adding = false;
    }
    // The masks replace what is under them with their own level (opaque, so the default blend paints straight over), in
    // the order they were added: the draw order, so a nearer wall's mask covers a farther one's.
    for (int m = 0; m < s_mask_count; m++)
    {
        const Vector2d *points = &s_mask_points[s_masks[m].first];
        unsigned char level = s_masks[m].level;
        ColourRgba colour = {level, level, level, 255};
        for (int i = 1; i + 1 < s_masks[m].count; i++) // A fan: the masks are convex
        {
            Gfx2d_DrawTriangleColours(points[0], points[i], points[i + 1], colour, colour, colour);
        }
    }
    EndTextureMode(); // Resets the translation
    Gfx2d_ResumeClip();
    s_finished = true; // Ready for the post-process (LightMap_TakeImage)
}

bool LightMap_TakeImage(unsigned int *out_texture_id, Vector2d *out_origin, Vector2d *out_size)
{
    if (!s_finished || !IsRenderTextureValid(s_target))
    {
        return false;
    }
    s_finished = false;
    *out_texture_id = s_target.texture.id;
    *out_origin = s_origin;
    *out_size = (Vector2d){(float)s_width, (float)s_height};
    return true;
}

void LightMap_ClearMasks(void)
{
    s_mask_count = 0;
    s_mask_point_count = 0;
}

void LightMap_AddMask(const Vector2d *points, int count, float brightness)
{
    if (!points || count < 3 || count > LIGHT_MAP_MASK_MAX_POINTS || s_mask_count >= LIGHT_MAP_MAX_MASKS ||
        s_mask_point_count + count > LIGHT_MAP_MAX_MASK_POINTS)
    {
        return;
    }
    // The brightness at the map's half scale (1 -> 128, 2 -> 255), kept within what the map can store.
    float level = isfinite(brightness) ? fminf(fmaxf(brightness * LIGHT_MAP_SCALE * 255.0f, 0.0f), 255.0f) : 128.0f;
    s_masks[s_mask_count++] =
        (LightMapMask){.first = s_mask_point_count, .count = count, .level = (unsigned char)(level + 0.5f)};
    for (int i = 0; i < count; i++)
    {
        s_mask_points[s_mask_point_count++] = points[i];
    }
}

void LightMap_Apply(void)
{
    if (!IsRenderTextureValid(s_target))
    {
        return;
    }
    // Doubled multiply: with source factor DST_COLOR and destination factor SRC_COLOR the blend gives
    // src * dst + dst * src = 2 * light * pixel, which decodes the half-scale map (128 = unchanged, 255 = 2x) in the
    // same single pass. The doubled alpha saturates, which is harmless on the screen.
    rlSetBlendFactors(RL_DST_COLOR, RL_SRC_COLOR, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM);
    RenderImage_Draw(s_target, (float)s_origin.x, (float)s_origin.y, (float)s_width, (float)s_height, WHITE);
    EndBlendMode();
}

void LightMap_Shutdown(void)
{
    RenderImage_Unload(&s_target);
    RenderImage_Unload(&s_scratch);
}
