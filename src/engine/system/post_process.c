/**********************************************************************************************
*
*   POST PROCESS MODULE
*
*   World-layer retro render styles: presets, live parameters and the low-res scene logic. All
*   graphics-library calls live behind post_process_backend.h, so this file does not include raylib.
*   See post_process.h for the overall pipeline.
*
**********************************************************************************************/
#include <math.h>
#include <stdbool.h>
#include "common/common.h" // LOG_*
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText
#include "system/post_process.h"
#include "system/post_process_backend.h"

// Shader body location, relative to the working directory (resources/ is copied beside the exe).
#define POST_SHADER_PATH "resources/shaders/post_process.fs"

// Preset table, indexed by PostFxStyle (NONE's row is unused: it only switches the pass off).
static const PostFxParams style_presets[POSTFX_STYLE_COUNT] = {
    [POSTFX_STYLE_NONE] = {1.0f, 0.0f, 0.0f},
    [POSTFX_STYLE_16BIT] = {3.0f, 8.0f, 0.5f},
    [POSTFX_STYLE_8BIT] = {5.0f, 4.0f, 0.9f},
};

static bool post_loaded = false;                       // Shader compiled and ready
static bool post_enabled = false;                      // Pass on/off
static PostFxParams live_params = {3.0f, 8.0f, 0.5f};  // Editable parameters (16-bit look by default)

// State of the scene currently being drawn (between BeginScene and EndScene).
static bool scene_active = false;
static int scene_scale = 1;          // Window pixels per retro pixel while the scene is active
static Vector2d scene_origin = {0};  // Window-pixel top-left of the scene region
static Vector2d scene_size = {0};    // Window-pixel size of the scene region

// Read the shader body and hand it to the backend to compile.
void PostFX_Init(void)
{
    if (post_loaded)
    {
        return;
    }

    char *body = FS_ReadFileText(POST_SHADER_PATH);
    if (!body)
    {
        LOG_WARN("POSTFX: could not read %s; post-processing disabled", POST_SHADER_PATH);
        return;
    }

    post_loaded = PostFXBackend_Init(body);
    FS_FreeFileText(body);
    if (post_loaded)
    {
        LOG_INFO("POSTFX: shader loaded (press ` to cycle styles)");
    }
}

void PostFX_Shutdown(void)
{
    PostFXBackend_Shutdown();
    post_loaded = false;
    scene_active = false;
    scene_scale = 1;
}

// True when two parameter sets are equal (exact compare is fine: presets copy the same literals).
static bool ParamsEqual(const PostFxParams *a, const PostFxParams *b)
{
    return a->pixel_size == b->pixel_size && a->colour_levels == b->colour_levels &&
           a->dither_strength == b->dither_strength;
}

void PostFX_SetStyle(PostFxStyle style)
{
    if (style <= POSTFX_STYLE_NONE || style >= POSTFX_STYLE_COUNT)
    {
        post_enabled = false; // NONE (or invalid): off, live values kept so the tab keeps showing them.
    }
    else
    {
        live_params = style_presets[style];
        post_enabled = true;
    }
    LOG_INFO("POSTFX: style %d (shader loaded: %s)", (int)PostFX_GetStyle(), post_loaded ? "yes" : "NO");
}

PostFxStyle PostFX_GetStyle(void)
{
    if (!post_enabled)
    {
        return POSTFX_STYLE_NONE;
    }
    for (int i = POSTFX_STYLE_NONE + 1; i < POSTFX_STYLE_COUNT; i++)
    {
        if (ParamsEqual(&live_params, &style_presets[i]))
        {
            return (PostFxStyle)i;
        }
    }
    return POSTFX_STYLE_CUSTOM;
}

void PostFX_CycleStyle(void)
{
    PostFxStyle current = PostFX_GetStyle();
    // CUSTOM steps to NONE; presets step to the next (wrapping back to NONE).
    PostFX_SetStyle(current == POSTFX_STYLE_CUSTOM ? POSTFX_STYLE_NONE
                                                   : (PostFxStyle)((current + 1) % POSTFX_STYLE_COUNT));
}

void PostFX_SetEnabled(bool enabled)
{
    post_enabled = enabled;
}

bool PostFX_IsEnabled(void)
{
    return post_enabled;
}

PostFxParams PostFX_GetParams(void)
{
    return live_params;
}

void PostFX_SetPixelSize(float pixel_size)
{
    // Whole numbers only: one retro pixel is an integer number of window pixels.
    live_params.pixel_size = fmaxf(1.0f, floorf(pixel_size + 0.5f));
}

void PostFX_SetColourLevels(float colour_levels)
{
    live_params.colour_levels = fmaxf(0.0f, colour_levels);
}

void PostFX_SetDitherStrength(float dither_strength)
{
    live_params.dither_strength = fminf(2.0f, fmaxf(0.0f, dither_strength));
}

// True when the pass should run this frame (enabled and the shader compiled).
static bool PostFX_IsActive(void)
{
    return post_loaded && post_enabled;
}

// Whole-number scale of one retro pixel in window pixels (>= 1), taken from the live pixel size.
static int PostFX_Scale(void)
{
    int scale = (int)(live_params.pixel_size + 0.5f);
    return scale < 1 ? 1 : scale;
}

float PostFX_LineWidth(float width)
{
    // Inside the low-res scene a line thinner than one retro pixel would fall between pixel centres
    // and vanish, so it is widened to exactly one retro pixel (scene_scale window pixels).
    return (scene_scale > 1) ? fmaxf(width, (float)scene_scale) : width;
}

// How the low-res pass works: the world is drawn into a small target (the region divided by the
// scale) under a transform that maps window-pixel coordinates onto it. Every world draw call keeps
// using window-pixel coordinates, so layout, camera and mouse picking are untouched, yet drawing
// lands on the coarse pixel grid. EndScene then enlarges the target N times with point filtering.
// This is how real low-res hardware behaves: one retro pixel is exactly one texel, so nothing is
// lost between samples and moving things snap to the grid.
void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end)
{
    if (!PostFX_IsActive())
    {
        return;
    }

    Vector2d size = {pixel_end.x - pixel_origin.x, pixel_end.y - pixel_origin.y};
    int scale = PostFX_Scale();
    int width = (int)ceilf((float)size.x / (float)scale);
    int height = (int)ceilf((float)size.y / (float)scale);
    if (width < 1 || height < 1)
    {
        return; // Degenerate region: nothing to draw into; EndScene sees scene_active == false.
    }

    PostFXBackend_BeginTarget(width, height, scale, pixel_origin);
    scene_scale = scale;
    scene_origin = pixel_origin;
    scene_size = size;
    scene_active = true;
}

void PostFX_EndScene(void)
{
    if (!scene_active)
    {
        return;
    }
    scene_active = false;
    int scale = scene_scale;
    scene_scale = 1; // World draws after this point are no longer low-res.

    PostFXBackend_EndTarget();
    PostFXBackend_Present(scene_origin, scene_size, scale, &live_params);
}
