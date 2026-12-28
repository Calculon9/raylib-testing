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
#include "system/gfx2d.h" // Gfx2d_SetLineSampling (the layer's sample spacing, for the line rule in math/line_raster.h)
#include "system/style_catalogue.h" // The style presets and names
#include "system/shaders.h" // SHADER_PATH (the source tree's file in a debug build)
#include "system/light_map.h" // LightMap_TakeImage (a lit scene's light map, applied in the shader)
#include "system/frame_profiler.h" // PROFILE_BEGIN / PROFILE_END (the post-processing phase)

// Shader body location: the source tree's in a debug build, else the copy beside the exe (system/shaders.h).
#define POST_SHADER_PATH SHADER_PATH("post_process.fs")


static bool post_loaded = false;                       // Shader compiled and ready
static PostFxParams live_params = POSTFX_PARAMS_NEUTRAL; // Editable parameters (OFF until a style is applied)

// ---- The settings table ------------------------------------------------------------------------------------------

static const PostFxChoice s_sampling_choices[POSTFX_SAMPLING_COUNT] = {{"sharp", "SHARP"}, {"soft", "SOFT"}};
static const PostFxChoice s_quantise_choices[POSTFX_QUANTISE_COUNT] = {{"colour", "COLOUR"},
                                                                       {"brightness", "BRIGHTNESS"}};
static const PostFxChoice s_dither_choices[POSTFX_DITHER_COUNT] = {
    {"bayer", "BAYER"}, {"noise", "NOISE"}, {"halftone", "HALFTONE"}, {"lines", "LINES"}, {"crosshatch", "HATCH"}};
static const PostFxChoice s_grain_choices[POSTFX_GRAIN_COUNT] = {{"mono", "MONO"}, {"colour", "COLOUR"}};
static const PostFxChoice s_dither_grid_choices[POSTFX_DITHER_GRID_COUNT] = {{"retro", "RETRO PX"},
                                                                             {"screen", "SCREEN PX"}};

// When a choice is in effect (PostFxField.active): each looks at the values of the struct its table describes.
// How a retro pixel takes its colour only while the pixels are larger than one window pixel.
static bool SamplingInEffect(const void *values)
{
    return ((const PostFxParams *)values)->pixel_size > 1.0f;
}

// The colour levels only while there is no palette (a palette replaces them).
static bool LevelsUsed(const void *values)
{
    return ((const PostFxParams *)values)->palette_count < 2;
}

// How colours are reduced (Match by) only while a palette or a level above 1 reduces them.
static bool QuantiseInEffect(const void *values)
{
    const PostFxParams *p = (const PostFxParams *)values;
    return p->palette_count >= 2 || p->colour_levels > 1.0f || p->levels_rgb[0] > 1.0f || p->levels_rgb[1] > 1.0f ||
           p->levels_rgb[2] > 1.0f;
}

// The split tone's colours and balance only while it has strength.
static bool SplitInEffect(const void *values)
{
    return ((const PostFxParams *)values)->split > 0.0f;
}

// The haze colour only while there is haze.
static bool HazeInEffect(const void *values)
{
    return ((const PostFxParams *)values)->haze > 0.0f;
}

// The dither pattern and its shape only while the dither has strength.
static bool DitherInEffect(const void *values)
{
    return ((const PostFxParams *)values)->dither_strength > 0.0f;
}

// The Bayer grid size only while there is dither and its pattern is BAYER.
static bool BayerInEffect(const void *values)
{
    const PostFxParams *p = (const PostFxParams *)values;
    return p->dither_strength > 0.0f && p->dither_type == POSTFX_DITHER_BAYER;
}

// The edge threshold and colour only while there are edge lines.
static bool EdgeInEffect(const void *values)
{
    return ((const PostFxParams *)values)->edge > 0.0f;
}

// The grain's colour and size only while there is grain.
static bool GrainInEffect(const void *values)
{
    return ((const PostFxParams *)values)->grain > 0.0f;
}

// The pattern's shape and darkness only while a pattern is chosen.
static bool PatternInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->pattern != POSTFX_PATTERN_NONE;
}

// The mask layout only while the mask has strength.
static bool MaskInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->mask_strength > 0.0f;
}

// The vignette's shape only while it darkens.
static bool VignetteInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->vignette > 0.0f;
}

// The dots' size and roundness only while they darken the gaps.
static bool DotsInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->dots > 0.0f;
}
// The glow's threshold and size only while it has strength.
static bool BloomInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->bloom > 0.0f;
}

// The custom filter's parameters only while it is on.
static bool CustomInEffect(const void *values)
{
    return ((const PostFxEffects *)values)->custom != 0;
}

// One row per setting: key, kind, where it is, range, whole numbers, choices, when it is in effect. The keys "pixel",
// "levels" and "dither" are the original styles.json names, so older files still load.
// TABLE_STRUCT names the struct the table being written describes (the macros read it where they are used).
// ON: the value a first click switches it on to, or POSTFX_DRAG_ONLY (see PostFxField.on_value).
#define NUMBER(KEY, MEMBER, MIN, MAX, WHOLE, ON) NUMBER_IF(KEY, MEMBER, MIN, MAX, WHOLE, ON, NULL)
// A number that only has an effect while ACTIVE (one of the *InEffect functions above) holds: the dither scale only
// while there is dither. A panel dims it otherwise.
#define NUMBER_IF(KEY, MEMBER, MIN, MAX, WHOLE, ON, ACTIVE) \
    {KEY, POSTFX_FIELD_NUMBER, offsetof(TABLE_STRUCT, MEMBER), MIN, MAX, WHOLE, NULL, 0, ACTIVE, ON, NULL}
// ACTIVE: when the choice is in effect (one of the *InEffect functions above), or NULL for always; SWITCH: the key of
// the number that puts it into effect (switched on when the choice is picked while it is off), or NULL.
#define CHOICE(KEY, MEMBER, CHOICES, ACTIVE, SWITCH) \
    {KEY, POSTFX_FIELD_CHOICE, offsetof(TABLE_STRUCT, MEMBER), 0.0f, 0.0f, false, CHOICES, (int)(sizeof CHOICES / sizeof CHOICES[0]), ACTIVE, NAN, SWITCH}
// A colour that only has an effect while ACTIVE holds (every colour setting tints another's effect).
#define COLOUR_IF(KEY, MEMBER, ACTIVE) {KEY, POSTFX_FIELD_COLOUR, offsetof(TABLE_STRUCT, MEMBER), 0.0f, 1.0f, false, NULL, 0, ACTIVE, NAN, NULL}
#define TABLE_STRUCT PostFxParams
static const PostFxField s_fields[] = {
    // Pixels
    NUMBER("pixel", pixel_size, 1.0f, 64.0f, true, 3.0f),
    NUMBER("pixel_aspect", pixel_aspect, 0.25f, 4.0f, false, 2.0f),
    CHOICE("sampling", sampling, s_sampling_choices, SamplingInEffect, "pixel"),
    NUMBER("chroma", chroma, 0.0f, 1.0f, false, 0.3f),
    // Tone
    NUMBER("exposure", exposure, -4.0f, 4.0f, false, 0.5f),
    NUMBER("brightness", brightness, -1.0f, 1.0f, false, 0.1f),
    NUMBER("contrast", contrast, -1.0f, 2.0f, false, 0.3f),
    NUMBER("gamma", gamma, 0.2f, 5.0f, false, 1.3f),
    NUMBER("toe", toe, -1.0f, 1.0f, false, 0.2f),
    NUMBER("shoulder", shoulder, -1.0f, 1.0f, false, 0.2f),
    // Colour
    NUMBER("saturation", saturation, -1.0f, 2.0f, false, 0.3f),
    NUMBER("vibrance", vibrance, -1.0f, 2.0f, false, 0.4f),
    NUMBER("hue", hue, -180.0f, 180.0f, false, 30.0f),
    NUMBER("temperature", temperature, -1.0f, 1.0f, false, 0.2f),
    NUMBER("tint", tint, -1.0f, 1.0f, false, 0.2f),
    // Split tone
    COLOUR_IF("shadow_colour", shadow_colour, SplitInEffect),
    COLOUR_IF("highlight_colour", highlight_colour, SplitInEffect),
    NUMBER("split", split, 0.0f, 1.0f, false, 0.3f),
    NUMBER_IF("split_balance", split_balance, -1.0f, 1.0f, false, POSTFX_DRAG_ONLY, SplitInEffect),
    // Haze
    NUMBER("haze", haze, 0.0f, 1.0f, false, 0.3f),
    COLOUR_IF("haze_colour", haze_colour, HazeInEffect),
    // Colours: the levels (unused while a palette replaces them) and how colours are matched, by levels or palette.
    // The palette colours themselves are not a table setting.
    NUMBER_IF("levels", colour_levels, 0.0f, 256.0f, true, 8.0f, LevelsUsed),
    NUMBER_IF("levels_r", levels_rgb[0], 0.0f, 256.0f, true, 8.0f, LevelsUsed),
    NUMBER_IF("levels_g", levels_rgb[1], 0.0f, 256.0f, true, 8.0f, LevelsUsed),
    NUMBER_IF("levels_b", levels_rgb[2], 0.0f, 256.0f, true, 4.0f, LevelsUsed),
    CHOICE("quantise", quantise, s_quantise_choices, QuantiseInEffect, "levels"),
    // Dither
    NUMBER("dither", dither_strength, 0.0f, 2.0f, false, 0.5f),
    CHOICE("dither_type", dither_type, s_dither_choices, DitherInEffect, "dither"),
    // The Bayer grid size: 2, 4 or 8 (a power of two, snapped), only while the pattern is BAYER.
    {"dither_matrix", POSTFX_FIELD_NUMBER, offsetof(PostFxParams, dither_matrix), 2.0f, 8.0f, true, NULL, 0,
     BayerInEffect, POSTFX_DRAG_ONLY, NULL, true},
    NUMBER_IF("dither_scale", dither_scale, 1.0f, 16.0f, true, POSTFX_DRAG_ONLY, DitherInEffect),
    NUMBER_IF("dither_rate", dither_rate, 0.0f, 60.0f, false, 4.0f, DitherInEffect),
    NUMBER_IF("dither_angle", dither_angle, -180.0f, 180.0f, false, POSTFX_DRAG_ONLY, DitherInEffect),
    // Whether the cells are counted in retro pixels or window pixels (a fine pattern inside large pixels).
    CHOICE("dither_grid", dither_grid, s_dither_grid_choices, DitherInEffect, "dither"),
    // Edge lines
    NUMBER("edge", edge, 0.0f, 1.0f, false, 0.5f),
    NUMBER_IF("edge_threshold", edge_threshold, 0.0f, 1.0f, false, POSTFX_DRAG_ONLY, EdgeInEffect),
    COLOUR_IF("edge_colour", edge_colour, EdgeInEffect),
    // Grain
    NUMBER("grain", grain, 0.0f, 1.0f, false, 0.2f),
    NUMBER_IF("grain_size", grain_size, 1.0f, 16.0f, true, POSTFX_DRAG_ONLY, GrainInEffect),
    NUMBER_IF("grain_rate", grain_rate, 0.0f, 60.0f, false, POSTFX_DRAG_ONLY, GrainInEffect),
    CHOICE("grain_colour", grain_colour, s_grain_choices, GrainInEffect, "grain"),
};
#undef TABLE_STRUCT

// The effects table (PostFxEffects), in the order the EFFECTS tab shows them.
static const PostFxChoice s_pattern_choices[POSTFX_PATTERN_COUNT] = {
    {"none", "NONE"}, {"lines", "LINES"}, {"grid", "GRID"}, {"dots", "DOTS"}};
static const PostFxChoice s_mask_choices[POSTFX_MASK_COUNT] = {{"columns", "COLUMNS"}, {"slots", "SLOTS"}};
static const PostFxChoice s_switch_choices[POSTFX_SWITCH_COUNT] = {{"off", "OFF"}, {"on", "ON"}};
#define TABLE_STRUCT PostFxEffects
static const PostFxField s_effects_fields[] = {
    // Pattern
    CHOICE("pattern", pattern, s_pattern_choices, NULL, NULL),
    NUMBER_IF("pattern_spacing", pattern_spacing, 1.0f, 64.0f, true, POSTFX_DRAG_ONLY, PatternInEffect),
    NUMBER_IF("pattern_thickness", pattern_thickness, 0.5f, 32.0f, false, POSTFX_DRAG_ONLY, PatternInEffect),
    NUMBER_IF("pattern_angle", pattern_angle, -180.0f, 180.0f, false, POSTFX_DRAG_ONLY, PatternInEffect),
    NUMBER_IF("pattern_dark", pattern_dark, 0.0f, 1.0f, false, 0.22f, PatternInEffect),
    // Mask
    CHOICE("mask", mask, s_mask_choices, MaskInEffect, "mask_strength"),
    NUMBER_IF("mask_width", mask_width, 1.0f, 8.0f, true, POSTFX_DRAG_ONLY, MaskInEffect),
    NUMBER("mask_strength", mask_strength, 0.0f, 0.5f, false, 0.05f),
    // Vignette
    NUMBER("vignette", vignette, 0.0f, 50.0f, false, 1.6f),
    NUMBER_IF("vignette_radius", vignette_radius, 0.0f, 1.0f, false, POSTFX_DRAG_ONLY, VignetteInEffect),
    NUMBER_IF("vignette_falloff", vignette_falloff, 0.5f, 8.0f, false, POSTFX_DRAG_ONLY, VignetteInEffect),
    NUMBER_IF("vignette_roundness", vignette_roundness, 0.0f, 1.0f, false, POSTFX_DRAG_ONLY, VignetteInEffect),
    // Warp
    NUMBER("curve", curve, 0.0f, 0.5f, false, 0.1f),
    NUMBER("corner", corner, 0.0f, 0.25f, false, POSTFX_DRAG_ONLY),
    // Dots
    NUMBER("dots", dots, 0.0f, 1.0f, false, 1.0f),
    NUMBER_IF("dot_size", dot_size, 0.2f, 1.0f, false, POSTFX_DRAG_ONLY, DotsInEffect),
    NUMBER_IF("dot_roundness", dot_roundness, 0.0f, 1.0f, false, POSTFX_DRAG_ONLY, DotsInEffect),
    // Glow
    NUMBER("bloom", bloom, 0.0f, 1.0f, false, 0.6f),
    NUMBER_IF("bloom_threshold", bloom_threshold, 0.0f, 1.0f, false, POSTFX_DRAG_ONLY, BloomInEffect),
    NUMBER_IF("bloom_size", bloom_size, 1.0f, 6.0f, true, POSTFX_DRAG_ONLY, BloomInEffect),
    // Cel
    NUMBER("cel_bands", cel_bands, 0.0f, 8.0f, true, 3.0f),
    // Custom filter
    CHOICE("custom", custom, s_switch_choices, NULL, NULL),
    NUMBER_IF("custom_p1", custom_params[0], -100.0f, 100.0f, false, POSTFX_DRAG_ONLY, CustomInEffect),
    NUMBER_IF("custom_p2", custom_params[1], -100.0f, 100.0f, false, POSTFX_DRAG_ONLY, CustomInEffect),
    NUMBER_IF("custom_p3", custom_params[2], -100.0f, 100.0f, false, POSTFX_DRAG_ONLY, CustomInEffect),
    NUMBER_IF("custom_p4", custom_params[3], -100.0f, 100.0f, false, POSTFX_DRAG_ONLY, CustomInEffect),
};
#undef TABLE_STRUCT
#undef NUMBER
#undef NUMBER_IF
#undef CHOICE
#undef COLOUR_IF

const PostFxField *PostFX_Fields(int *out_count)
{
    if (out_count)
    {
        *out_count = (int)(sizeof s_fields / sizeof s_fields[0]);
    }
    return s_fields;
}

const PostFxField *PostFX_EffectsFields(int *out_count)
{
    if (out_count)
    {
        *out_count = (int)(sizeof s_effects_fields / sizeof s_effects_fields[0]);
    }
    return s_effects_fields;
}

const PostFxField *PostFX_FindField(const PostFxField *fields, int count, const char *key)
{
    for (int i = 0; fields && key && i < count; i++)
    {
        if (!strcmp(fields[i].key, key))
        {
            return &fields[i];
        }
    }
    return NULL;
}

void PostFX_ClampFields(const PostFxField *fields, int count, void *values)
{
    if (!fields || !values)
    {
        return;
    }
    unsigned char *base = (unsigned char *)values;
    for (int i = 0; i < count; i++)
    {
        const PostFxField *field = &fields[i];
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            float *value = (float *)(base + field->offset);
            float clamped = isfinite(*value) ? fminf(fmaxf(*value, field->minimum), field->maximum) : field->minimum;
            *value = field->whole ? floorf(clamped + 0.5f) : clamped;
            if (field->power_of_two && *value > 0.0f)
            {
                // Snap to the nearest power of two, nearest by ratio (rounded in log2 space): 2.83 .. 5.66 is 4.
                *value = exp2f(roundf(log2f(*value)));
            }
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            int *value = (int *)(base + field->offset);
            *value = (*value >= 0 && *value < field->choice_count) ? *value : 0;
        }
        else
        {
            float *rgb = (float *)(base + field->offset);
            for (int c = 0; c < 3; c++)
            {
                rgb[c] = isfinite(rgb[c]) ? fminf(fmaxf(rgb[c], 0.0f), 1.0f) : 0.0f;
            }
        }
    }
}

void PostFX_ClampParams(PostFxParams *params)
{
    if (!params)
    {
        return;
    }
    PostFX_ClampFields(s_fields, (int)(sizeof s_fields / sizeof s_fields[0]), params);
    params->palette_count = (params->palette_count >= 2 && params->palette_count <= POSTFX_PALETTE_MAX)
                                ? params->palette_count
                                : 0;
}

bool PostFX_ParamsEqual(const PostFxParams *a, const PostFxParams *b)
{
    // Every member before the palette is 4 bytes, so the struct has no padding there and the bytes compare exactly.
    return memcmp(a, b, offsetof(PostFxParams, palette)) == 0 &&
           memcmp(a->palette, b->palette, sizeof a->palette[0] * (size_t)a->palette_count) == 0;
}

// ---- Effects -----------------------------------------------------------------------------------------------------

static PostFxEffects live_effects = POSTFX_EFFECTS_NEUTRAL; // The live effects (every effect off by default)

void PostFX_ClampEffects(PostFxEffects *effects)
{
    PostFX_ClampFields(s_effects_fields, (int)(sizeof s_effects_fields / sizeof s_effects_fields[0]), effects);
}

bool PostFX_EffectsEqual(const PostFxEffects *a, const PostFxEffects *b)
{
    return memcmp(a, b, sizeof *a) == 0; // Every member is 4 bytes, so there is no padding to differ
}

bool PostFX_EffectsUseScreen(const PostFxEffects *e)
{
    return (e->pattern != POSTFX_PATTERN_NONE && e->pattern_dark > 0.0f) || e->mask_strength > 0.0f ||
           e->vignette > 0.0f || e->curve > 0.0f || e->dots > 0.0f;
}

int PostFX_ActiveCelBands(void)
{
    return (live_effects.cel_bands >= 2.0f) ? (int)live_effects.cel_bands : 0;
}

PostFxEffects PostFX_GetEffects(void)
{
    return live_effects;
}

void PostFX_SetEffects(const PostFxEffects *effects)
{
    if (effects)
    {
        live_effects = *effects;
        PostFX_ClampEffects(&live_effects);
    }
}

static int base_effects = STYLE_INDEX_OFF; // The effects preset the live effects were last set from

void PostFX_SetEffectsPreset(int preset)
{
    const EffectsPreset *found = EffectsCatalogue_Get(preset);
    if (!found)
    {
        preset = STYLE_INDEX_OFF;
        found = EffectsCatalogue_Get(preset); // OFF: every effect off
    }
    live_effects = found->effects;
    base_effects = preset;
}

int PostFX_GetBaseEffects(void)
{
    return base_effects;
}

bool PostFX_EffectsEdited(void)
{
    const EffectsPreset *base = EffectsCatalogue_Get(base_effects);
    return !base || !PostFX_EffectsEqual(&live_effects, &base->effects);
}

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
static bool layer_screen = false;     // The open layer is presented with the screen effects (fixed when it opens)
static float layer_block = 1.0f;      // Target texels per retro pixel, each way (2 with SOFT sampling, else 1)
static Vector2d scene_origin = {0};   // Window-pixel top-left of the scene region
static Vector2d scene_size = {0};     // Window-pixel size of the scene region
static int layer_slot = -1;           // The backend target slot the open layer draws into

// A LIT scene (PostFX_BeginScene with `lit`: the 2D view's light map is laid over it) keeps its layers and presents them
// only at PostFX_EndScene, after the light map has been built, so the shader can multiply the light in BEFORE the look
// (grading, levels, dither): lit colours then land on the levels like any other. Every layer of a lit scene goes into
// its own target (even one that would otherwise be drawn straight to the screen), held until it is presented.
#define POSTFX_MAX_PENDING_LAYERS 8
typedef struct PendingLayer
{
    int slot;          // Its target
    float scale;       // Window pixels per texel
    float block;       // Texels per retro pixel (0: no retro style)
    bool retro;
    bool screen;       // Presented with the screen effects
    LayerStyle style;
} PendingLayer;
static bool scene_lit = false; // The open scene is lit and the shader can apply the light map
static PendingLayer pending_layers[POSTFX_MAX_PENDING_LAYERS];
static int pending_count = 0;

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

bool PostFX_ReloadShader(void)
{
    char *body = FS_ReadFileText(POST_SHADER_PATH);
    if (!body)
    {
        LOG_WARN("POSTFX: could not read %s", POST_SHADER_PATH);
        return false;
    }
    // The first successful compile also switches the pass on (it was off when the shader failed at start-up).
    bool compiled = post_loaded ? PostFXBackend_Reload(body) : PostFXBackend_Init(body);
    FS_FreeFileText(body);
    post_loaded = post_loaded || compiled;
    return compiled;
}

void PostFX_Shutdown(void)
{
    PostFXBackend_Shutdown();
    post_loaded = false;
    scene_open = false;
    layer_active = false;
}

// True when a look changes the image at all: anything but the neutral values (OFF). A neutral look is drawn straight
// to the screen, so OFF costs nothing; there is no separate on / off switch to get out of step with the values.
static bool ParamsActive(const PostFxParams *params)
{
    static const PostFxParams neutral = POSTFX_PARAMS_NEUTRAL;
    return !PostFX_ParamsEqual(params, &neutral);
}

static int base_style = POSTFX_STYLE_OFF; // The style the live values were last set from

void PostFX_SetStyle(int style)
{
    const RenderStyle *preset = StyleCatalogue_Get(style);
    if (!preset)
    {
        style = POSTFX_STYLE_OFF;
        preset = StyleCatalogue_Get(style); // OFF: the neutral values
    }
    live_params = preset->params;
    base_style = style;
    LOG_INFO("POSTFX: style %d (shader loaded: %s)", style, post_loaded ? "yes" : "NO");
}

int PostFX_GetBaseStyle(void)
{
    return base_style;
}

bool PostFX_StyleEdited(void)
{
    const RenderStyle *base = StyleCatalogue_Get(base_style);
    return !base || !PostFX_ParamsEqual(&live_params, &base->params);
}

int PostFX_NextStyle(void)
{
    return (base_style + 1) % StyleCatalogue_Count(); // Wraps back to OFF
}

void PostFX_SetRenderScale(float scale)
{
    // Clamped to [POSTFX_MIN_RENDER_SCALE, POSTFX_MAX_RENDER_SCALE]; a non-number (NaN fails the test) keeps 1 (none).
    render_scale = (scale >= POSTFX_MIN_RENDER_SCALE) ? fminf(scale, POSTFX_MAX_RENDER_SCALE)
                   : (scale < POSTFX_MIN_RENDER_SCALE) ? POSTFX_MIN_RENDER_SCALE : 1.0f;
}

PostFxParams PostFX_GetParams(void)
{
    return live_params;
}

void PostFX_SetParams(const PostFxParams *params)
{
    if (params)
    {
        live_params = *params;
        PostFX_ClampParams(&live_params);
    }
}

// Whole-number scale of one retro pixel in window pixels (>= 1) for a parameter set.
static int ScaleForParams(const PostFxParams *params)
{
    int scale = (int)(params->pixel_size + 0.5f);
    return scale < 1 ? 1 : scale;
}


// The global style: the live (editable) parameters, through the pass unless they are neutral.
static LayerStyle GlobalLayerStyle(void)
{
    return (LayerStyle){.enabled = ParamsActive(&live_params), .params = live_params};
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
    return (LayerStyle){.enabled = ParamsActive(&style->params), .params = style->params};
}
// Two layer styles draw identically when both are off, or both are on with the same parameters.
static bool LayerStylesEqual(const LayerStyle *a, const LayerStyle *b)
{
    if (a->enabled != b->enabled)
    {
        return false;
    }
    return !a->enabled || PostFX_ParamsEqual(&a->params, &b->params);
}

// Present one finished layer: through the shader with its look (a retro layer), the screen effects and / or `light` (the
// light map, may be NULL), else a plain copy. Block 0 tells the shader the layer has no retro pixels to snap to.
static void PresentLayer(const PendingLayer *layer, const PostFxLightMap *light)
{
    PostFXBackend_Present(layer->slot, scene_origin, scene_size, layer->scale, layer->block,
                          layer->retro ? &layer->style.params : NULL, layer->screen ? &live_effects : NULL, light);
}

// Present the lit scene's held layers in the order they were drawn (each over the last), then free their targets.
static void PresentPendingLayers(const PostFxLightMap *light)
{
    for (int i = 0; i < pending_count; i++)
    {
        PresentLayer(&pending_layers[i], light);
    }
    pending_count = 0;
    PostFXBackend_ReleaseReserved();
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
    layer_screen = PostFX_EffectsUseScreen(&live_effects) && post_loaded; // So do the screen effects
    float scale = layer_retro ? (float)ScaleForParams(&layer_style.params) : 1.0f / render_scale;
    if (!layer_retro && !layer_screen && render_scale == 1.0f && !scene_lit)
    {
        return; // Plain layer, no supersampling, no screen effect and no light map: straight to the screen.
    }
    // SOFT sampling: the retro layer is drawn at twice the density (two texels per retro pixel each way) and the shader
    // averages every texel of a retro pixel's block into it (at a pixel aspect of 1, a 2 x 2 block read by one smoothly
    // filtered sample at its centre; a wider or taller block takes several such samples, see sampleCell).
    bool soft = layer_retro && layer_style.params.sampling == POSTFX_SAMPLING_SOFT;
    layer_block = soft ? 2.0f : 1.0f;
    scale /= layer_block;

    int width = (int)ceilf(scene_size.x / scale);
    int height = (int)ceilf(scene_size.y / scale);
    if (width < 1 || height < 1)
    {
        return; // Degenerate region: nothing to draw into, so draw straight to the screen.
    }

    // Smooth filtering only for a supersampled layer (scale <= 1). A reduced-resolution layer (render scale below 1)
    // is enlarged with point filtering so its pixels stay crisp blocks, like a retro layer, instead of blurring.
    const bool smooth = soft || (!layer_retro && scale <= 1.0f);
    layer_slot = PostFXBackend_BeginTarget(width, height, scale, scene_origin, smooth, scene_lit);
    if (layer_slot < 0 && scene_lit)
    {
        // Every target is held by this lit scene's earlier layers: present them now (unlit, the map is not built yet)
        // to free their targets. Only a scene with more styled layers than targets gets here.
        PresentPendingLayers(NULL);
        layer_slot = PostFXBackend_BeginTarget(width, height, scale, scene_origin, smooth, true);
    }
    if (layer_slot < 0)
    {
        return; // No target to be had: straight to the screen.
    }
    layer_scale = scale;
    layer_active = true;
    // Inside a low-res layer the screen is built from point samples, one per retro pixel, so every line and outline is
    // drawn at the width the line rule gives (math/line_raster.h): a whole number of retro pixels along its dominant
    // axis, which can neither fall between the samples and vanish nor cover more samples at one position than another.
    // The rule needs the layer's sample spacing, which is the retro pixel as the shader reads it (blockSize in
    // post_process.fs): `layer_block` texels (2 with SOFT sampling, which draws two texels per retro pixel and averages
    // them) made wider by a pixel aspect above 1 or taller by one below 1, each texel `scale` window pixels. A supersampled
    // layer needs no rule: the transform widens a line by the render scale, so it shrinks back exactly. A reduced-resolution
    // layer (scale above 1) is point sampled like a retro one, one texel per sample.
    const float aspect = fmaxf(layer_style.params.pixel_aspect, 0.01f);
    const float block_x = layer_retro ? layer_block * fmaxf(aspect, 1.0f) : 1.0f;
    const float block_y = layer_retro ? layer_block * fmaxf(1.0f / aspect, 1.0f) : 1.0f;
    Gfx2d_SetLineSampling((layer_retro || scale > 1.0f) ? (Vector2d){scale * block_x, scale * block_y}
                                                      : (Vector2d){0.0f, 0.0f});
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
    Gfx2d_SetLineSampling((Vector2d){0.0f, 0.0f}); // Draws after this point are no longer low-res: lines keep their own width.
    PostFXBackend_EndTarget();
    const PendingLayer layer = {.slot = layer_slot, .scale = layer_scale, .block = layer_retro ? layer_block : 0.0f,
                                .retro = layer_retro, .screen = layer_screen, .style = layer_style};
    if (scene_lit && pending_count < POSTFX_MAX_PENDING_LAYERS)
    {
        pending_layers[pending_count++] = layer; // Presented at PostFX_EndScene, with the light map
        return;
    }
    PresentLayer(&layer, NULL);
}

void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end, bool lit)
{
    // The scene opens even without the shader: retro layers then draw plain, but supersampling still works. A lit scene
    // needs the shader to apply its light map; without it the caller lays the map over the screen afterwards instead.
    scene_origin = pixel_origin;
    scene_size = (Vector2d){pixel_end.x - pixel_origin.x, pixel_end.y - pixel_origin.y};
    scene_open = true;
    scene_lit = lit && post_loaded;
    pending_count = 0;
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

void PostFX_EndDrawing(void)
{
    // The last layer is finished: presented now (an unlit scene) or held for PostFX_EndScene (a lit one).
    if (scene_open)
    {
        CloseLayer();
    }
}

bool PostFX_AppliesLightMap(void)
{
    return scene_open && scene_lit;
}

void PostFX_EndScene(void)
{
    if (!scene_open)
    {
        return;
    }
    CloseLayer(); // (Nothing when PostFX_EndDrawing has closed it)
    // A lit scene's layers, with the light map built since PostFX_EndDrawing multiplied in (none built: as they are).
    PostFxLightMap light = {0};
    const bool built = scene_lit && LightMap_TakeImage(&light.texture_id, &light.origin, &light.size);
    PROFILE_BEGIN(PROF_POSTFX);
    PresentPendingLayers(built ? &light : NULL);
    PROFILE_END(PROF_POSTFX);
    scene_open = false;
    scene_lit = false;
}