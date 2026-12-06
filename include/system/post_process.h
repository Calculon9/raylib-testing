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
*   Bottom panel's SETTINGS tab edits it directly, so a preset can be tweaked into a custom look.
*
**********************************************************************************************/
#ifndef POST_PROCESS_H
#define POST_PROCESS_H

#include <stdbool.h>
#include <stddef.h>        // size_t (the settings table's offsets)
#include "math/cvectors.h" // Vector2d

// Render styles are the presets of the style catalogue (system/style_catalogue.h), addressed by index: 0 is OFF (the
// pass is off: zero overhead, output identical to drawing straight to the screen), 1.. are the catalogue's styles.
#define POSTFX_STYLE_OFF 0     // The built-in OFF style
#define POSTFX_STYLE_CUSTOM -1 // Reported by PostFX_GetStyle when the live values match no style

// How a palette style maps colours onto its palette (see post_process.fs).
#define POSTFX_PALETTE_MAX 16 // Colours in one palette (the shader's uniform array size)
typedef enum PostFxPaletteMode
{
    POSTFX_PALETTE_NEAREST = 0, // Each pixel becomes the closest palette colour (Game Boy, PICO-8, CGA)
    POSTFX_PALETTE_RAMP = 1     // Brightness runs smoothly along the palette in list order (sepia, duotone)
} PostFxPaletteMode;

// How each retro pixel takes its colour (the "sampling" setting).
typedef enum PostFxSampling
{
    POSTFX_SAMPLING_SHARP = 0, // One point: thin details stay crisp, but can shimmer as things move
    POSTFX_SAMPLING_SOFT = 1,  // The mean of the area it covers (drawn at twice the density, averaged): steadier, blurrier
    POSTFX_SAMPLING_COUNT
} PostFxSampling;

// What the colour levels step (the "quantise" setting).
typedef enum PostFxQuantise
{
    POSTFX_QUANTISE_COLOUR = 0,     // Each channel on its own (the hardware look)
    POSTFX_QUANTISE_BRIGHTNESS = 1, // Brightness only, the hue kept smooth (a painted posterise)
    POSTFX_QUANTISE_COUNT
} PostFxQuantise;

// The pattern that breaks up the steps between levels (the "dither_type" setting).
typedef enum PostFxDitherType
{
    POSTFX_DITHER_BAYER2 = 0,  // Ordered 2 x 2 grid: coarse cross-hatch
    POSTFX_DITHER_BAYER4,      // Ordered 4 x 4 grid (the original look)
    POSTFX_DITHER_BAYER8,      // Ordered 8 x 8 grid: finest gradients
    POSTFX_DITHER_NOISE,       // Irregular, even grain (interleaved gradient noise)
    POSTFX_DITHER_HALFTONE,    // Printed dots that grow with darkness
    POSTFX_DITHER_LINES,       // Lines that thicken with darkness
    POSTFX_DITHER_CROSSHATCH,  // Two crossed sets of lines
    POSTFX_DITHER_COUNT
} PostFxDitherType;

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
    float dither_scale;    // Retro pixels per dither cell (whole numbers)
    float dither_rate;     // Pattern changes per second (0 = still)
    float dither_angle;    // Degrees the halftone, lines and crosshatch patterns are turned
    // Edge lines: ink drawn where the colour changes sharply
    float edge;            // How strongly (0 = none)
    float edge_threshold;  // Brightness step that counts as an edge (0 .. 1)
    float edge_colour[3];  // RGB 0..1
    // Grain
    float grain;           // Noise over the image, changing every frame (0 = none)
    float grain_size;      // Retro pixels per grain (whole numbers)
    int grain_colour;      // PostFxGrainColour
    // Palette (a palette, palette_count >= 2, replaces the colour levels)
    int palette_count;     // Palette colours in use; 0 = no palette
    int palette_mode;      // PostFxPaletteMode
    float palette[POSTFX_PALETTE_MAX][3]; // Palette colours, RGB 0..1 (shader-ready)
} PostFxParams;

// A full PostFxParams initialiser: every setting neutral except the three classic ones, so a style that only sets those
// looks exactly as it did before the other settings existed. POSTFX_PARAMS_NEUTRAL leaves the image unchanged.
#define POSTFX_PARAMS(PIXEL, LEVELS, DITHER)                                                                       \
    {                                                                                                               \
        .pixel_size = (PIXEL), .pixel_aspect = 1.0f, .sampling = POSTFX_SAMPLING_SHARP, .gamma = 1.0f,               \
        .shadow_colour = {0.5f, 0.5f, 0.5f}, .highlight_colour = {0.5f, 0.5f, 0.5f},                                \
        .haze_colour = {0.85f, 0.85f, 0.85f}, .colour_levels = (LEVELS), .quantise = POSTFX_QUANTISE_COLOUR,          \
        .dither_strength = (DITHER), .dither_type = POSTFX_DITHER_BAYER4, .dither_scale = 1.0f,                      \
        .edge_threshold = 0.1f, .grain_size = 1.0f, .grain_colour = POSTFX_GRAIN_MONO,                               \
        .palette_mode = POSTFX_PALETTE_NEAREST                                                                      \
    }
#define POSTFX_PARAMS_NEUTRAL POSTFX_PARAMS(1.0f, 0.0f, 0.0f)

// ---- The settings table -------------------------------------------------------------------------
// One row per setting of PostFxParams (the palette colours aside): its styles.json key, what kind of value it is, where
// it is and its range. The clamp, the style catalogue's loader and saver and the SETTINGS tab all read it.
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
    const char *key;      // styles.json key, and the SETTINGS tab binding name after "style."
    PostFxFieldKind kind;
    size_t offset;        // Byte offset of the value in PostFxParams
    float minimum;        // NUMBER range
    float maximum;
    bool whole;           // NUMBER: rounded to whole numbers
    const PostFxChoice *choices; // CHOICE: the choices, indexed by value
    int choice_count;
} PostFxField;

// The settings table and its length.
const PostFxField *PostFX_Fields(int *out_count);
// The setting with styles.json key `key`, or NULL.
const PostFxField *PostFX_FindField(const char *key);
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

// Apply a style (a catalogue index): OFF disables the pass; any other style copies its values into the live
// parameters and enables it. Out-of-range indices are treated as OFF.
void PostFX_SetStyle(int style);

// The style after the current one (wraps around, OFF included); from a custom look, OFF. The style hotkey applies it
// through GraphicsSettings_SetRenderStyle, so the choice is saved.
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

// The CRT effects, independent of the style: they apply on top of whatever every layer looks like, OFF included (an OFF
// layer is then drawn through the shader at full resolution while any is on). Each is a strength; 0 turns it off.
typedef struct PostFxCrt
{
    float curve;            // Barrel bulge of the screen edges, with rounded black corners
    float scanline;         // How much one window row in every `scanline_spacing` is darkened
    float grille;           // How much each column favours its red, green or blue channel
    float vignette;         // Edge darkening
    float scanline_spacing; // Window rows from one scanline to the next (whole, at least 2)
    float grille_width;     // Window pixels per grille column (whole, at least 1)
} PostFxCrt;

// The default strength of each CRT effect, and the default scanline spacing and grille column width (the EFFECTS tab
// tunes them; graphics_settings.h holds their ranges).
#define POSTFX_CRT_CURVE 0.10f
#define POSTFX_CRT_SCANLINE 0.22f
#define POSTFX_CRT_GRILLE 0.05f
#define POSTFX_CRT_VIGNETTE 1.6f
#define POSTFX_CRT_SCANLINE_SPACING 3.0f
#define POSTFX_CRT_GRILLE_WIDTH 1.0f

void PostFX_SetCrt(PostFxCrt crt);

// The style whose values the live parameters currently equal, OFF while disabled, or POSTFX_STYLE_CUSTOM when
// enabled with values that match no style.
int PostFX_GetStyle(void);

// Enable / disable the pass without touching the parameters.
void PostFX_SetEnabled(bool enabled);
bool PostFX_IsEnabled(void);

// The live look, and replacing it (clamped to the settings table's ranges). A changed look that matches no style is a
// custom one (PostFX_GetStyle reports POSTFX_STYLE_CUSTOM).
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
void PostFX_BeginScene(Vector2d pixel_origin, Vector2d pixel_end);

// Finish the world layer: enlarge the low-res image back into the region through the shader. No-op
// when the pass is off.
void PostFX_EndScene(void);

#endif // POST_PROCESS_H
