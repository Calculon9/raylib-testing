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

// The look of one layer of the scene: whether it goes through the low-res pass, and with which parameters.
typedef struct LayerStyle
{
    bool enabled;
    PostFxParams params;
} LayerStyle;

// State of the scene currently being drawn (between BeginScene and EndScene). A scene is a sequence of LAYERS, one per
// run of consecutive draws that share a style: the global style, or a world's own (PostFX_SelectWorldStyle). Each layer
// is drawn into a target at its own pixel size and presented to the screen when the next layer starts or the scene ends.
static bool scene_open = false;      // BeginScene has run and EndScene has not
static bool layer_active = false;     // The open layer draws into a low-res target (false: straight to the screen)
static LayerStyle layer_style = {0};  // Style of the open layer
static int layer_scale = 1;           // Window pixels per retro pixel of the open layer's target
static int scene_scale = 1;           // layer_scale while a low-res layer is open, else 1 (read by PostFX_LineWidth)
static Vector2d scene_origin = {0};   // Window-pixel top-left of the scene region
static Vector2d scene_size = {0};     // Window-pixel size of the scene region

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
    scene_open = false;
    layer_active = false;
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

// Whole-number scale of one retro pixel in window pixels (>= 1) for a parameter set.
static int ScaleForParams(const PostFxParams *params)
{
    int scale = (int)(params->pixel_size + 0.5f);
    return scale < 1 ? 1 : scale;
}

float PostFX_LineWidth(float width)
{
    // Inside a low-res layer a line thinner than one retro pixel would fall between pixel centres
    // and vanish, so it is widened to exactly one retro pixel (scene_scale window pixels).
    return (scene_scale > 1) ? fmaxf(width, (float)scene_scale) : width;
}

// The global style: the pass switched on or off with the live (editable) parameters.
static LayerStyle GlobalLayerStyle(void)
{
    return (LayerStyle){.enabled = post_enabled, .params = live_params};
}

// ---- Per-world styles ------------------------------------------------------------------------
// A world's style id is 0 (inherit) or 1 + a PostFxStyle: 1 = OFF, 2 = 16-BIT, 3 = 8-BIT.
static const char *const world_style_names[WORLD_STYLE_COUNT] = {"inherit", "off", "16bit", "8bit"};

const char *PostFX_WorldStyleName(int style_id)
{
    return (style_id >= 0 && style_id < WORLD_STYLE_COUNT) ? world_style_names[style_id] : NULL;
}

bool PostFX_WorldStyleFromName(const char *name, int *out_style_id)
{
    for (int i = 0; name && out_style_id && i < WORLD_STYLE_COUNT; i++)
    {
        if (strcmp(name, world_style_names[i]) == 0)
        {
            *out_style_id = i;
            return true;
        }
    }
    return false;
}

// The layer style a world style id selects. Inherit (or an unknown id) means the global style.
static LayerStyle StyleForWorldId(int style_id)
{
    if (style_id <= WORLD_STYLE_INHERIT || style_id >= WORLD_STYLE_COUNT)
    {
        return GlobalLayerStyle();
    }
    PostFxStyle preset = (PostFxStyle)(style_id - 1);
    return (LayerStyle){.enabled = (preset != POSTFX_STYLE_NONE), .params = style_presets[preset]};
}

// Two layer styles draw identically when both are off, or both are on with the same parameters.
static bool LayerStylesEqual(const LayerStyle *a, const LayerStyle *b)
{
    if (a->enabled != b->enabled)
    {
        return false;
    }
    return !a->enabled || ParamsEqual(&a->params, &b->params);
}

// Start drawing the layer described by layer_style: into a low-res target when it is enabled, otherwise straight to the
// screen. How a low-res layer works: the world is drawn into a small target (the region divided by the scale) under a
// transform that maps window-pixel coordinates onto it. Every draw call keeps using window-pixel coordinates, so layout,
// camera and mouse picking are untouched, yet drawing lands on the coarse pixel grid. The layer is later enlarged N times
// with point filtering. This is how real low-res hardware behaves: one retro pixel is exactly one texel, so nothing is
// lost between samples and moving things snap to the grid.
static void OpenLayer(void)
{
    layer_active = false;
    scene_scale = 1;
    if (!layer_style.enabled)
    {
        return;
    }

    int scale = ScaleForParams(&layer_style.params);
    int width = (int)ceilf((float)scene_size.x / (float)scale);
    int height = (int)ceilf((float)scene_size.y / (float)scale);
    if (width < 1 || height < 1)
    {
        return; // Degenerate region: nothing to draw into, so draw straight to the screen.
    }

    PostFXBackend_BeginTarget(width, height, scale, scene_origin);
    layer_scale = scale;
    scene_scale = scale;
    layer_active = true;
}

// Finish the open layer: enlarge its target into the region through the shader. A no-op for a layer drawn straight to the
// screen.
static void CloseLayer(void)
{
    if (!layer_active)
    {
        return;
    }
    layer_active = false;
    scene_scale = 1; // Draws after this point are no longer low-res.
    PostFXBackend_EndTarget();
    PostFXBackend_Present(scene_origin, scene_size, layer_scale, &layer_style.params);
}

void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end)
{
    scene_open = false;
    scene_scale = 1;
    if (!post_loaded)
    {
        return; // No shader: every layer draws straight to the screen.
    }

    scene_origin = pixel_origin;
    scene_size = (Vector2d){pixel_end.x - pixel_origin.x, pixel_end.y - pixel_origin.y};
    scene_open = true;
    layer_style = GlobalLayerStyle();
    OpenLayer();
}

void PostFX_SelectWorldStyle(int style_id)
{
    if (!scene_open)
    {
        return;
    }

    LayerStyle wanted = StyleForWorldId(style_id);
    if (LayerStylesEqual(&wanted, &layer_style))
    {
        return; // Same look as the open layer: keep drawing into it.
    }
    CloseLayer();
    layer_style = wanted;
    OpenLayer();
}

void PostFX_EndScene(void)
{
    if (!scene_open)
    {
        return;
    }
    CloseLayer();
    scene_open = false;
    scene_scale = 1;
}