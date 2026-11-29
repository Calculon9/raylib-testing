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
#include "system/gfx2d.h" // Gfx_SuspendClip / Gfx_ResumeClip around the off-screen image

static RenderTexture2D s_target = {0};
static Vector2d s_origin = {0}; // Window-pixel region the image covers
static int s_width = 0;
static int s_height = 0;
static bool s_adding = false; // LightMap_BeginLights has switched to additive blending

// Scale one channel to the map's half scale, rounding to nearest so full white stores as 128 (exactly "unchanged").
static unsigned char EncodeChannel(unsigned char channel)
{
    return (unsigned char)((float)channel * LIGHT_MAP_SCALE + 0.5f);
}

ColourRgba LightMap_Encode(ColourRgba light)
{
    return (ColourRgba){EncodeChannel(light.r), EncodeChannel(light.g), EncodeChannel(light.b), 255};
}

bool LightMap_Begin(Vector2d origin, Vector2d size, ColourRgba ambient)
{
    int width = (int)ceilf(size.x);
    int height = (int)ceilf(size.y);
    if (width < 1 || height < 1)
    {
        return false;
    }
    // One image, remade only when the viewport size changes.
    if (!IsRenderTextureValid(s_target) || s_target.texture.width != width || s_target.texture.height != height)
    {
        if (IsRenderTextureValid(s_target))
        {
            UnloadRenderTexture(s_target);
        }
        s_target = LoadRenderTexture(width, height);
        if (!IsRenderTextureValid(s_target))
        {
            return false;
        }
        SetTextureFilter(s_target.texture, TEXTURE_FILTER_BILINEAR);
    }
    s_origin = origin;
    s_width = width;
    s_height = height;

    // The viewport clip is in window pixels, which do not line up with the image, so it is lifted while drawing into it.
    Gfx_SuspendClip();
    BeginTextureMode(s_target);
    ClearBackground((Color){ambient.r, ambient.g, ambient.b, 255});
    rlTranslatef(-(float)origin.x, -(float)origin.y, 0.0f);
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
    EndTextureMode(); // Resets the translation
    Gfx_ResumeClip();
}

void LightMap_Apply(void)
{
    if (!IsRenderTextureValid(s_target))
    {
        return;
    }
    // Doubled multiply: with source factor DST_COLOR and destination factor SRC_COLOR the blend gives
    // src * dst + dst * src = 2 * light * pixel, which decodes the half-scale map (128 = unchanged, 255 = 2x) in the
    // same single pass. The doubled alpha saturates, which is harmless on the screen. Render textures are stored upside
    // down, so the source height is negated to flip it back.
    rlSetBlendFactors(RL_DST_COLOR, RL_SRC_COLOR, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM);
    DrawTexturePro(s_target.texture, (Rectangle){0.0f, 0.0f, (float)s_width, -(float)s_height},
                   (Rectangle){(float)s_origin.x, (float)s_origin.y, (float)s_width, (float)s_height},
                   (Vector2){0.0f, 0.0f}, 0.0f, WHITE);
    EndBlendMode();
}

void LightMap_Shutdown(void)
{
    if (IsRenderTextureValid(s_target))
    {
        UnloadRenderTexture(s_target);
    }
    s_target = (RenderTexture2D){0};
}
