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
#include <string.h> // memcmp (palette compare)
#include "common/common.h" // LOG_*
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText
#include "system/post_process.h"
#include "system/post_process_backend.h"
#include "system/gfx2d.h" // Gfx_SetMinLineWidth (keeps thin lines visible in a low-res layer)
#include "system/style_catalogue.h" // The style presets and names

// Shader body location, relative to the working directory (resources/ is copied beside the exe).
#define POST_SHADER_PATH "resources/shaders/post_process.fs"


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
static bool layer_active = false;     // The open layer draws into a target (false: straight to the screen)
static bool layer_retro = false;      // ... a low-res retro target (false: a supersampled one)
static LayerStyle layer_style = {0};  // Style of the open layer
static float layer_scale = 1.0f;      // Window pixels per texel of the open layer's target (< 1 when supersampled)
static float render_scale = 1.0f;     // Supersampling of OFF layers (PostFX_SetRenderScale); 1 = none
static PostFxCrt crt_effects = {0};   // The CRT effects (PostFX_SetCrt), on top of every layer; all 0 = none
static bool layer_crt = false;        // The open layer is presented with them (fixed when it opens)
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
}

// True when two parameter sets are equal (exact compare is fine: presets copy the same values). Only the palette
// colours in use are compared.
static bool ParamsEqual(const PostFxParams *a, const PostFxParams *b)
{
    return a->pixel_size == b->pixel_size && a->colour_levels == b->colour_levels &&
           a->dither_strength == b->dither_strength && a->palette_count == b->palette_count &&
           a->palette_mode == b->palette_mode &&
           memcmp(a->palette, b->palette, sizeof a->palette[0] * (size_t)a->palette_count) == 0;
}

void PostFX_SetStyle(int style)
{
    const RenderStyle *preset = (style > POSTFX_STYLE_OFF) ? StyleCatalogue_Get(style) : NULL;
    if (!preset)
    {
        post_enabled = false; // OFF (or invalid): off, live values kept so the tab keeps showing them.
    }
    else
    {
        live_params = preset->params;
        post_enabled = true;
    }
    LOG_INFO("POSTFX: style %d (shader loaded: %s)", (int)PostFX_GetStyle(), post_loaded ? "yes" : "NO");
}

int PostFX_GetStyle(void)
{
    if (!post_enabled)
    {
        return POSTFX_STYLE_OFF;
    }
    int count = StyleCatalogue_Count();
    for (int i = POSTFX_STYLE_OFF + 1; i < count; i++)
    {
        if (ParamsEqual(&live_params, &StyleCatalogue_Get(i)->params))
        {
            return i;
        }
    }
    return POSTFX_STYLE_CUSTOM;
}

int PostFX_NextStyle(void)
{
    int current = PostFX_GetStyle();
    // CUSTOM steps to OFF; styles step to the next (wrapping back to OFF).
    return current == POSTFX_STYLE_CUSTOM ? POSTFX_STYLE_OFF : (current + 1) % StyleCatalogue_Count();
}

void PostFX_SetCrt(PostFxCrt crt)
{
    crt_effects = crt;
}

// True when any CRT effect is on.
static bool AnyCrtEffect(void)
{
    return crt_effects.curve > 0.0f || crt_effects.scanline > 0.0f || crt_effects.grille > 0.0f ||
           crt_effects.vignette > 0.0f;
}

void PostFX_SetRenderScale(float scale)
{
    // At least 1 (no supersampling), at most the limit; a non-number keeps none.
    render_scale = (scale >= 1.0f) ? fminf(scale, POSTFX_MAX_RENDER_SCALE) : 1.0f;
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


// The global style: the pass switched on or off with the live (editable) parameters.
static LayerStyle GlobalLayerStyle(void)
{
    return (LayerStyle){.enabled = post_enabled, .params = live_params};
}

// ---- Per-world styles ------------------------------------------------------------------------
// A world's style id is 0 (inherit) or 1 + a catalogue index: 1 = OFF, 2 = the first file style, ...


int PostFX_WorldStyleCount(void)
{
    return 1 + StyleCatalogue_Count();
}

const char *PostFX_WorldStyleName(int style_id)
{
    if (style_id == WORLD_STYLE_INHERIT)
    {
        return "inherit";
    }
    const RenderStyle *style = StyleCatalogue_Get(style_id - 1);
    return style ? style->name : NULL;
}

bool PostFX_WorldStyleFromName(const char *name, int *out_style_id)
{
    if (!name || !out_style_id)
    {
        return false;
    }
    if (!strcmp(name, "inherit"))
    {
        *out_style_id = WORLD_STYLE_INHERIT;
        return true;
    }
    int index = StyleCatalogue_FindByName(name);
    if (index < 0)
    {
        return false;
    }
    *out_style_id = 1 + index;
    return true;
}

// The layer style a world style id selects. Inherit (or an unknown id) means the global style.
static LayerStyle StyleForWorldId(int style_id)
{
    const RenderStyle *style = (style_id > WORLD_STYLE_INHERIT) ? StyleCatalogue_Get(style_id - 1) : NULL;
    if (!style)
    {
        return GlobalLayerStyle();
    }
    return (LayerStyle){.enabled = (style_id - 1 != POSTFX_STYLE_OFF), .params = style->params};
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

// Start drawing the layer described by layer_style. A layer with a retro style is drawn into a low-res target; one without
// is supersampled when the render scale is above 1, and otherwise drawn straight to the screen.
//
// How a target layer works: the world is drawn into a target of the region's size divided by the scale, under a transform
// that maps window-pixel coordinates onto it. Every draw call keeps using window-pixel coordinates, so layout, camera and
// mouse picking are untouched. A retro layer (scale a whole number above 1) is later enlarged with point filtering: one
// retro pixel is exactly one texel, so moving things snap to the grid, as on real low-res hardware. A supersampled layer
// (scale below 1) is drawn at more texels than window pixels and shrunk back with smooth filtering, which averages
// several texels into each window pixel and so smooths every edge.
static void OpenLayer(void)
{
    layer_active = false;
    layer_retro = layer_style.enabled && post_loaded; // A retro style needs the shader; without it the layer is plain
    layer_crt = AnyCrtEffect() && post_loaded;        // So do the CRT effects
    float scale = layer_retro ? (float)ScaleForParams(&layer_style.params) : 1.0f / render_scale;
    if (!layer_retro && !layer_crt && render_scale <= 1.0f)
    {
        return; // Plain layer, no supersampling and no CRT effect: straight to the screen.
    }

    int width = (int)ceilf(scene_size.x / scale);
    int height = (int)ceilf(scene_size.y / scale);
    if (width < 1 || height < 1)
    {
        return; // Degenerate region: nothing to draw into, so draw straight to the screen.
    }

    PostFXBackend_BeginTarget(width, height, scale, scene_origin, !layer_retro);
    layer_scale = scale;
    layer_active = true;
    // Inside a low-res layer a line thinner than one retro pixel would fall between pixel centres and vanish, so every
    // line and outline is widened to at least one retro pixel (scale window pixels) until the layer closes. A
    // supersampled layer needs no floor: the transform widens a line by the render scale, so it shrinks back exactly.
    Gfx_SetMinLineWidth(layer_retro ? scale : 0.0f);
}
// Finish the open layer: resize its target into the region (a retro layer through the shader, a supersampled one as a plain smooth copy). A no-op for a layer drawn straight to the
// screen.
static void CloseLayer(void)
{
    if (!layer_active)
    {
        return;
    }
    layer_active = false;
    Gfx_SetMinLineWidth(0.0f); // Draws after this point are no longer low-res: lines keep their own width.
    PostFXBackend_EndTarget();
    PostFXBackend_Present(scene_origin, scene_size, layer_scale, layer_retro ? &layer_style.params : NULL,
                          layer_crt ? &crt_effects : NULL);
}

void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end)
{
    // The scene opens even without the shader: retro layers then draw plain, but supersampling still works.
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
}