/**********************************************************************************************
*
*   POST PROCESS MODULE
*
*   Owns the world-layer post-processing pass (retro "render style"). The world is drawn into a
*   window-sized render texture, then presented through a fragment shader that pixelates and
*   colour-quantises it. The UI is drawn afterwards at native resolution, so it is never filtered.
*
*   Because the render texture matches the window size and the shader only resamples it, no
*   coordinates change: mouse picking and viewport maths keep working untouched.
*
*   The live parameters are one editable PostFxParams struct. Presets copy values into it, and the
*   Visual panel's LOOK tab edits it directly, so a preset can be tweaked into a custom look.
*
**********************************************************************************************/
#ifndef POST_PROCESS_H
#define POST_PROCESS_H

#include <math.h>          // NAN (POSTFX_DRAG_ONLY)
#include <stdbool.h>
#include <stddef.h>        // size_t (the settings table's offsets)
#include "math/cvectors2d.h" // Vector2d

// Render styles are the presets of the style catalogue (system/style_catalogue.h), addressed by index: 0 is OFF (the
// pass is off: zero overhead, output identical to drawing straight to the screen), 1.. are the catalogue's styles.
#define POSTFX_STYLE_OFF 0 // The built-in OFF style (the neutral values)

#define POSTFX_PALETTE_MAX 16 // Colours in one palette (the shader's uniform array size)

// How each retro pixel takes its colour (the "sampling" setting).
typedef enum PostFxSampling
{
    POSTFX_SAMPLING_SHARP = 0, // One point: thin details stay crisp, but can shimmer as things move
    POSTFX_SAMPLING_SOFT = 1,  // The mean of the area it covers (drawn at twice the density, averaged): steadier, blurrier
    POSTFX_SAMPLING_COUNT
} PostFxSampling;

// How colours are reduced, by the levels or onto the palette (the "quantise" setting, "Match by" in the LOOK tab).
typedef enum PostFxQuantise
{
    // Levels: each channel stepped on its own (the hardware look). Palette: each pixel becomes the closest palette
    // colour (Game Boy, PICO-8, CGA).
    POSTFX_QUANTISE_COLOUR = 0,
    // Levels: brightness stepped, the hue kept smooth (a painted posterise). Palette: brightness runs smoothly along the
    // palette in list order (sepia, duotone).
    POSTFX_QUANTISE_BRIGHTNESS = 1,
    POSTFX_QUANTISE_COUNT
} PostFxQuantise;

// The pattern that breaks up the steps between levels (the "dither_type" setting).
typedef enum PostFxDitherType
{
    POSTFX_DITHER_BAYER = 0,   // Ordered grid of dither_matrix x dither_matrix (2 coarse, 4 the original look, 8 finest)
    POSTFX_DITHER_NOISE,       // Irregular, even grain (interleaved gradient noise)
    POSTFX_DITHER_HALFTONE,    // Printed dots that grow with darkness
    POSTFX_DITHER_LINES,       // Lines that thicken with darkness
    POSTFX_DITHER_CROSSHATCH,  // Two crossed sets of lines
    POSTFX_DITHER_COUNT
} PostFxDitherType;

// What the dither pattern's cells are counted in (the "dither_grid" setting). With SCREEN a retro pixel keeps one colour
// but the threshold changes from window pixel to window pixel inside it, so large pixels show a fine dither pattern,
// as the PS1 dithered its 24-bit colour down to 15 bits at the output's own resolution.
typedef enum PostFxDitherGrid
{
    POSTFX_DITHER_GRID_RETRO = 0,  // Cells of dither_scale retro pixels (the pattern as big as the pixels; the default)
    POSTFX_DITHER_GRID_SCREEN = 1, // Cells of dither_scale window pixels (a fine pattern inside large pixels)
    POSTFX_DITHER_GRID_COUNT
} PostFxDitherGrid;

// How the grain varies (the "grain_colour" setting).
typedef enum PostFxGrainColour
{
    POSTFX_GRAIN_MONO = 0,   // The same noise on every channel (film grain)
    POSTFX_GRAIN_COLOUR = 1, // Different noise per channel (sensor noise)
    POSTFX_GRAIN_COUNT
} PostFxGrainColour;

// The live, editable look: one render style's values, sent to the shader as uniforms each frame. The shader applies
// them in this order: pixels, tone, colour, split tone, haze, levels and dither (or a palette, which replaces the
// levels), edge lines, grain. Every setting is described once in the settings table (PostFX_Fields), which clamps,
// loads, saves and binds it, so its range lives there. Keep the members 4 bytes each and the palette last:
// PostFX_ParamsEqual compares the struct bytes up to the palette.
typedef struct PostFxParams
{
    // Pixels
    float pixel_size;      // Window pixels per retro pixel, whole numbers (1 = full resolution)
    float pixel_aspect;    // Width of a retro pixel over its height (1 = square, 2 = double-wide)
    int sampling;          // PostFxSampling
    float chroma;          // Chromatic aberration: red and blue pulled apart toward the edges (0 = none)
    // Tone
    float exposure;        // Stops (doublings) of brightness, applied first (0 = none)
    float brightness;      // Added to every channel (0 = none)
    float contrast;        // Stretch around mid grey (0 = none, -1 = flat grey)
    float gamma;           // Midtone curve (1 = none; above 1 brighter midtones)
    float toe;             // Shadows: above 0 crushes them, below 0 lifts them
    float shoulder;        // Highlights: above 0 rolls them off softly
    // Colour
    float saturation;      // Colour strength (0 = none, -1 = grey)
    float vibrance;        // As saturation, but boosting dull colours more than vivid ones
    float hue;             // Degrees around the colour wheel
    float temperature;     // White balance: above 0 warmer, below cooler
    float tint;            // White balance: above 0 magenta, below green
    // Split tone: shadows pulled toward one colour, highlights toward another (only their hue matters)
    float shadow_colour[3];    // RGB 0..1
    float highlight_colour[3]; // RGB 0..1
    float split;               // How strongly (0 = none)
    float split_balance;       // Where shadows end and highlights begin (-1 .. 1; above 0 favours the highlights)
    // Haze: fades toward a colour higher up the screen (further away under the tilted camera)
    float haze;            // How strongly at the top (0 = none)
    float haze_colour[3];  // RGB 0..1
    // Levels
    float colour_levels;   // Levels per colour channel (8 -> 512 colours); <= 1 disables quantising
    float levels_rgb[3];   // Per channel override (red, green, blue); <= 1 uses colour_levels. RGB 3-3-2 is 8, 8, 4
    int quantise;          // PostFxQuantise
    // Dither
    float dither_strength; // Dither amount, 0 = off, ~1 = one full level of noise
    int dither_type;       // PostFxDitherType
    float dither_matrix;   // BAYER grid size: 2, 4 or 8
    float dither_scale;    // Retro pixels per dither cell (whole numbers)
    float dither_rate;     // Pattern changes per second (0 = still)
    float dither_angle;    // Degrees the halftone, lines and crosshatch patterns are turned
    int dither_grid;       // PostFxDitherGrid: dither cells over retro pixels, or over window pixels
    // Edge lines: ink drawn where the colour changes sharply
    float edge;            // How strongly (0 = none)
    float edge_threshold;  // Brightness step that counts as an edge (0 .. 1)
    float edge_colour[3];  // RGB 0..1
    // Grain
    float grain;           // Noise over the image (0 = none)
    float grain_size;      // Retro pixels per grain (whole numbers)
    int grain_colour;      // PostFxGrainColour
    float grain_rate;      // New grain patterns per second: 60 every frame, 0 static (one fixed pattern)
    // Palette (a palette, palette_count >= 2, replaces the colour levels)
    int palette_count;     // Palette colours in use; 0 = no palette (matched to it by `quantise`)
    float palette[POSTFX_PALETTE_MAX][3]; // Palette colours, RGB 0..1 (shader-ready)
} PostFxParams;

// A full PostFxParams initialiser: every setting neutral except the three classic ones, so a style that only sets those
// looks exactly as it did before the other settings existed. POSTFX_PARAMS_NEUTRAL leaves the image unchanged.
#define POSTFX_PARAMS(PIXEL, LEVELS, DITHER)                                                                       \
    {                                                                                                               \
        .pixel_size = (PIXEL), .pixel_aspect = 1.0f, .sampling = POSTFX_SAMPLING_SHARP, .gamma = 1.0f,               \
        .shadow_colour = {0.5f, 0.5f, 0.5f}, .highlight_colour = {0.5f, 0.5f, 0.5f},                                \
        .haze_colour = {0.85f, 0.85f, 0.85f}, .colour_levels = (LEVELS), .quantise = POSTFX_QUANTISE_COLOUR,          \
        .dither_strength = (DITHER), .dither_type = POSTFX_DITHER_BAYER, .dither_matrix = 4.0f,                     \
        .dither_scale = 1.0f,                                                                                       \
        .edge_threshold = 0.1f, .grain_size = 1.0f, .grain_colour = POSTFX_GRAIN_MONO,                               \
        .grain_rate = 60.0f,                                                                                        \
    }
#define POSTFX_PARAMS_NEUTRAL POSTFX_PARAMS(1.0f, 0.0f, 0.0f)

// ---- The settings table -------------------------------------------------------------------------
// One row per setting of PostFxParams (the palette colours aside): its styles.json key, what kind of value it is, where
// it is and its range. The clamp, the style catalogue's loader and saver and the LOOK tab all read it.
typedef enum PostFxFieldKind
{
    POSTFX_FIELD_NUMBER = 0, // A float, kept within [minimum, maximum] (and whole when `whole`)
    POSTFX_FIELD_CHOICE,     // An int, one of `choices` (the JSON stores the choice's name)
    POSTFX_FIELD_COLOUR,     // A float[3] RGB 0..1 (the JSON stores colour text, "#RRGGBB" or a palette name)
} PostFxFieldKind;

// A choice of a POSTFX_FIELD_CHOICE setting: its styles.json name and its chip label.
typedef struct PostFxChoice
{
    const char *name;
    const char *label;
} PostFxChoice;

typedef struct PostFxField
{
    const char *key;      // JSON key, and the binding name after "style." (or "fx." for an effects setting)
    PostFxFieldKind kind;
    size_t offset;        // Byte offset of the value in the table's struct (PostFxParams or PostFxEffects)
    float minimum;        // NUMBER range
    float maximum;
    bool whole;           // NUMBER: rounded to whole numbers
    const PostFxChoice *choices; // CHOICE: the choices, indexed by value
    int choice_count;
    // Whether the setting is in effect for the values of the table's struct (for example the dither type and scale only
    // while the dither strength is above 0), so a panel can show it as applied only then (a choice chip lit, a number
    // or colour field not dimmed); NULL = always.
    bool (*active)(const void *values);
    // NUMBER: the value a first click switches the setting on to from neutral (a panel's toggle slider), or
    // POSTFX_DRAG_ONLY for a value that only shapes another setting's effect (spacing, size, angle ...), which is
    // dragged or typed but not toggled.
    float on_value;
    // CHOICE: the key of the NUMBER setting that puts the choice into effect (the dither strength for the dither type),
    // which choosing it switches on when it is off; NULL when there is none (the choice always applies).
    const char *switch_key;
    // NUMBER: snapped to a power of two (the Bayer matrix size: 2, 4, 8), so a slider steps only through those.
    bool power_of_two;
} PostFxField;

#define POSTFX_DRAG_ONLY NAN // PostFxField.on_value of a setting that is not toggled

// The style settings table and its length.
const PostFxField *PostFX_Fields(int *out_count);
// The row of `fields` (`count` rows; any settings table) with key `key`, or NULL.
const PostFxField *PostFX_FindField(const PostFxField *fields, int count, const char *key);
// Keep every value of the struct at `values` that the table `fields` describes within its range: numbers clamped (and
// rounded when whole), choices in range, colours 0..1. Shared by the style and effects tables.
void PostFX_ClampFields(const PostFxField *fields, int count, void *values);
// Keep every value of `params` within its setting's range (choices in range, colours 0..1, the palette count sane).
void PostFX_ClampParams(PostFxParams *params);
// True when two looks draw identically: every setting equal, and the palette colours in use.
bool PostFX_ParamsEqual(const PostFxParams *a, const PostFxParams *b);

// Load the shader. Call once after InitWindow. Safe to call again (no-op if already loaded).
void PostFX_Init(void);

// Release the shader and render texture. Call before CloseWindow.
void PostFX_Shutdown(void);

// Recompile the shader from its file. True when it compiled (and now runs); false keeps the running version.
bool PostFX_ReloadShader(void);

// Apply a style (a catalogue index): its values become the live parameters (OFF's are neutral, so the pass stops) and
// it becomes the base style. Out-of-range indices are treated as OFF.
void PostFX_SetStyle(int style);

// The style after the base style (wraps around, OFF included). The style hotkey applies it through
// GraphicsSettings_SetRenderStyle, so the choice is saved.
int PostFX_NextStyle(void);

// Resolution multiplier of layers that have no retro style (OFF): 1 draws them straight to the screen. Above 1 (at most
// POSTFX_MAX_RENDER_SCALE) they are drawn into a target that many times the region's size and scaled back down with
// smooth filtering, which anti-aliases every edge (lines, polygons, texture borders) at the cost of render_scale^2 the
// pixels. The target is not multisampled, so this replaces the window's MSAA for those layers. Whole scales resample
// cleanly (at 2x each window pixel is the mean of four texels); other values can look slightly uneven. Below 1 (at
// least POSTFX_MIN_RENDER_SCALE) the target is smaller than the region and is enlarged with point filtering, giving
// crisp low-resolution blocks without the retro palette. Retro layers are unaffected (they are pixelated on purpose).
#define POSTFX_MIN_RENDER_SCALE 0.25f
#define POSTFX_MAX_RENDER_SCALE 2.0f
void PostFX_SetRenderScale(float render_scale);

// ---- Effects -----------------------------------------------------------------------------------
// The effects: one set over the whole world view, independent of the style, built from low-level settings (CRT
// scanlines, for example, are a Pattern of lines one pixel thick, three apart). The screen steps (pattern, mask,
// vignette, warp) run in the post-process shader on every layer, OFF included (an OFF layer is then drawn through the
// shader at full resolution while any is on); glow (bloom), cel shading and the custom filter are read by their own
// passes. Effects presets are the effects catalogue (system/style_catalogue.h); the live set is edited in the Bottom
// panel's EFFECTS tab. Every setting at its neutral value (POSTFX_EFFECTS_NEUTRAL, all zero) is off. Keep the members
// 4 bytes each: PostFX_EffectsEqual compares the struct bytes.

// The shape of the pattern (the "pattern" setting).
typedef enum PostFxPattern
{
    POSTFX_PATTERN_NONE = 0,
    POSTFX_PATTERN_LINES, // Lines (rows at angle 0: scanlines)
    POSTFX_PATTERN_GRID,  // Lines both ways
    POSTFX_PATTERN_DOTS,  // A dot at the centre of each cell
    POSTFX_PATTERN_COUNT
} PostFxPattern;

// The layout of the RGB mask (the "mask" setting).
typedef enum PostFxMask
{
    POSTFX_MASK_COLUMNS = 0, // Red, green and blue columns (an aperture grille)
    POSTFX_MASK_SLOTS,       // Columns shifted along band by band, with dark rows between (a slot mask)
    POSTFX_MASK_COUNT
} PostFxMask;

// Whether the custom filter runs (the "custom" setting).
typedef enum PostFxSwitch
{
    POSTFX_SWITCH_OFF = 0,
    POSTFX_SWITCH_ON,
    POSTFX_SWITCH_COUNT
} PostFxSwitch;

#define POSTFX_CUSTOM_PARAMS 4 // Tuning values of the custom filter (P1 .. P4, the shader's uParams)

typedef struct PostFxEffects
{
    // Pattern: darkens what it covers, in window pixels
    int pattern;             // PostFxPattern
    float pattern_spacing;   // Pixels from one line (or dot) to the next
    float pattern_thickness; // Pixels thick (a dot's diameter)
    float pattern_angle;     // Degrees the pattern is turned
    float pattern_dark;      // How much it darkens (0 = off)
    // Mask: tints window columns red, green and blue in turn
    int mask;                // PostFxMask
    float mask_width;        // Pixels per column
    float mask_strength;     // How strongly (0 = off)
    // Vignette: darkens toward the edges
    float vignette;          // How strongly (0 = off)
    float vignette_radius;   // Distance from the centre where it starts (0 .. 1, 0.5 = the screen's edge)
    float vignette_falloff;  // How it grows with distance (a power: 2 a soft fade, 1 a sharper one)
    float vignette_roundness; // 0 follows the screen's shape (an oval), 1 a circle
    // Warp: the screen bulges like a CRT tube, with rounded black corners
    float curve;             // Barrel bulge (0 = off)
    float corner;            // Corner radius, as a fraction of the screen
    // Dots: each retro pixel of the style is shown as a lit dot on a dark ground (an LED or dot-matrix display); it needs
    // a style with retro pixels (an OFF layer has none)
    float dots;              // How far the gaps between the dots darken (0 = off, 1 = fully dark)
    float dot_size;          // The dot's size as a fraction of the retro pixel (1 touches its neighbours)
    float dot_roundness;     // 0 a square dot, 1 a circle
    // Glow: bright parts glow into their surroundings (system/bloom.h)
    float bloom;             // Strength (0 = off)
    float bloom_threshold;   // Brightness (luminance 0 .. 1) above which a pixel starts to glow
    float bloom_size;        // Blur passes (whole); the glow's reach grows as their square root
    // Cel: the shading of solids snaps to bands of tone
    float cel_bands;         // Tones (whole; below 2 = off)
    // Custom: your own filter, resources/shaders/custom.fs (system/custom_filter.h)
    int custom;              // PostFxSwitch
    float custom_params[POSTFX_CUSTOM_PARAMS]; // Its tuning values P1 .. P4
} PostFxEffects;

// Every effect off. The values that only matter while an effect is on take their usual settings, so turning one on
// (its strength above 0) starts from a sensible look.
#define POSTFX_EFFECTS_NEUTRAL                                                                                      \
    {                                                                                                               \
        .pattern = POSTFX_PATTERN_NONE, .pattern_spacing = 3.0f, .pattern_thickness = 1.0f, .mask_width = 1.0f,     \
        .vignette_falloff = 2.0f, .corner = 0.05f, .dot_size = 0.85f, .dot_roundness = 1.0f,                         \
        .bloom_threshold = 0.9f, .bloom_size = 2.0f,                                                                \
        .custom = POSTFX_SWITCH_OFF, .custom_params = {1.0f, 1.0f, 1.0f, 1.0f}                                      \
    }

// The effects settings table (keys are the effects catalogue's JSON keys), and its length.
const PostFxField *PostFX_EffectsFields(int *out_count);
// Keep every value of `effects` within its setting's range.
void PostFX_ClampEffects(PostFxEffects *effects);
// True when two effects sets draw identically.
bool PostFX_EffectsEqual(const PostFxEffects *a, const PostFxEffects *b);
// True when any screen step (pattern, mask, vignette, warp, dots) is on, so the effects are sent to the shader (and even
// an OFF layer goes through it; the dots then draw nothing, as an OFF layer has no retro pixels).
bool PostFX_EffectsUseScreen(const PostFxEffects *effects);
// The cel shading band count the renderer uses: the live effects' bands, or 0 (smooth shading) below 2.
int PostFX_ActiveCelBands(void);

// The live effects, and replacing them (clamped).
PostFxEffects PostFX_GetEffects(void);
void PostFX_SetEffects(const PostFxEffects *effects);

// Apply an effects preset (an effects catalogue index; out of range = OFF, every effect off): the live effects become
// its values and it becomes the base preset.
void PostFX_SetEffectsPreset(int preset);
// The effects preset the live effects were last set from, and whether they have been edited since.
int PostFX_GetBaseEffects(void);
bool PostFX_EffectsEdited(void);

// The style the live parameters were last set from (PostFX_SetStyle; OFF at start-up), and whether they have been
// edited since (they no longer equal the style's values).
int PostFX_GetBaseStyle(void);
bool PostFX_StyleEdited(void);

// The live look, and replacing it (clamped to the settings table's ranges). The pass runs whenever the look is not the
// neutral one (OFF's values), so editing a value from OFF starts a look from neutral.
PostFxParams PostFX_GetParams(void);
void PostFX_SetParams(const PostFxParams *params);

// ---- Per-world styles ---------------------------------------------------------------------------
// A world carries a style id (World2d.style_id): 0 inherits (the parent world's style, else the global one), and 1 + a
// style index selects that style for the world (1 = OFF, 2 = the catalogue's first style, ...). The editable global style
// (the Visual panel) is what an inheriting world uses. Ids are only meaningful while the program runs; files store names.
#define WORLD_STYLE_INHERIT 0


// Number of world style ids: inherit plus every catalogue style.
int PostFX_WorldStyleCount(void);

// Name of a world style id ("inherit", then the catalogue names: "off", "16bit", ...), or NULL when out of range. Used by
// the scene file.
const char *PostFX_WorldStyleName(int style_id);

// The id of a world style name (the same names). Returns false when the name is unknown.
bool PostFX_WorldStyleFromName(const char *name, int *out_style_id);

// Switch the open scene to the effective style of the world about to be drawn (an id from Universe_ResolveWorldStyle; 0
// means the global style). When it differs from the style of the layer being drawn, that layer is presented to the screen
// and a new one begins at the new style's pixel size, so everything drawn afterwards uses it. Call it between the worlds of
// a draw, and with WORLD_STYLE_INHERIT afterwards to return to the global style. Does nothing outside a scene.
void PostFX_SelectWorldStyle(int style_id);

// Begin drawing the world layer into the window-pixel rectangle from `pixel_origin` to `pixel_end`
// (pass the game viewport's pixel_origin / pixel_end).
// The scene is rendered at 1/pixel_size of the region's resolution, but callers keep drawing in
// ordinary window-pixel coordinates: a transform maps them onto the small target. When the pass is
// off this does nothing, so world drawing goes straight to the screen as before.
//
// `lit`: the 2D view's light map will be built for this frame (UniverseRenderer_LightingActive). The scene's layers are
// then held and presented at PostFX_EndScene with the map multiplied in by the shader BEFORE the look, so lit colours
// are graded, reduced to the levels and dithered like the rest (with the pass off, PostFX_AppliesLightMap is false and
// the caller lays the map over the screen afterwards instead).
void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end, bool lit);

// The world is drawn: finish the last layer (an unlit scene presents it now). Other off-screen drawing (building the
// light map) may happen between this and PostFX_EndScene.
void PostFX_EndDrawing(void);

// Whether the open scene applies the light map itself (it is lit and the shader is running), so the caller must not lay
// it over the screen.
bool PostFX_AppliesLightMap(void);

// Finish the world layer: enlarge the low-res image back into the region through the shader (a lit scene: every held
// layer, with the light map built since PostFX_EndDrawing). No-op when the pass is off.
void PostFX_EndScene(void);

#endif // POST_PROCESS_H
