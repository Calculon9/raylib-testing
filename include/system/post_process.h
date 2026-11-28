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
*   Style tab in the utility panel edits it directly, so a preset can be tweaked into a custom look.
*
**********************************************************************************************/
#ifndef POST_PROCESS_H
#define POST_PROCESS_H

#include <stdbool.h>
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

// The live, editable effect parameters (sent to the shader as uniforms each frame). A palette (palette_count >= 2)
// replaces the per-channel colour levels.
typedef struct PostFxParams
{
    float pixel_size;      // Window pixels per retro pixel, whole numbers (1 = full resolution)
    float colour_levels;   // Levels per colour channel (8 -> 512 colours); <= 1 disables quantising
    float dither_strength; // Ordered (Bayer) dither amount, 0 = off, ~1 = one full level of noise
    int palette_count;     // Palette colours in use; 0 = no palette
    int palette_mode;      // PostFxPaletteMode
    float palette[POSTFX_PALETTE_MAX][3]; // Palette colours, RGB 0..1 (shader-ready)
} PostFxParams;

// Load the shader. Call once after InitWindow. Safe to call again (no-op if already loaded).
void PostFX_Init(void);

// Release the shader and render texture. Call before CloseWindow.
void PostFX_Shutdown(void);

// Apply a style (a catalogue index): OFF disables the pass; any other style copies its values into the live
// parameters and enables it. Out-of-range indices are treated as OFF.
void PostFX_SetStyle(int style);

// The style after the current one (wraps around, OFF included); from a custom look, OFF. The style hotkey applies it
// through GraphicsSettings_SetRenderStyle, so the choice is saved.
int PostFX_NextStyle(void);

// Supersampling of layers that have no retro style (OFF): 1 draws them straight to the screen; above 1 (at most
// POSTFX_MAX_RENDER_SCALE) they are drawn into a target that many times the region's size and scaled back down with
// smooth filtering, which anti-aliases every edge (lines, polygons, texture borders) at the cost of render_scale^2 the
// pixels. The target is not multisampled, so this replaces the window's MSAA for those layers. Whole scales resample
// cleanly (at 2x each window pixel is the mean of four texels); the settings only offer 2. Retro layers are unaffected
// (they are pixelated on purpose).
#define POSTFX_MAX_RENDER_SCALE 2.0f
void PostFX_SetRenderScale(float render_scale);

// The CRT effects, independent of the style: they apply on top of whatever every layer looks like, OFF included (an OFF
// layer is then drawn through the shader at full resolution while any is on). Each is a strength; 0 turns it off.
typedef struct PostFxCrt
{
    float curve;    // Barrel bulge of the screen edges, with rounded black corners
    float scanline; // How much every third window row is darkened
    float grille;   // How much each window column favours its red, green or blue channel
    float vignette; // Edge darkening
} PostFxCrt;

// The strength each CRT effect has when it is on (the settings only toggle them).
#define POSTFX_CRT_CURVE 0.10f
#define POSTFX_CRT_SCANLINE 0.22f
#define POSTFX_CRT_GRILLE 0.05f
#define POSTFX_CRT_VIGNETTE 1.6f

void PostFX_SetCrt(PostFxCrt crt);

// The style whose values the live parameters currently equal, OFF while disabled, or POSTFX_STYLE_CUSTOM when
// enabled with values that match no style.
int PostFX_GetStyle(void);

// Enable / disable the pass without touching the parameters.
void PostFX_SetEnabled(bool enabled);
bool PostFX_IsEnabled(void);

// Live parameters. Setters clamp to sane ranges (pixel size >= 1, levels >= 0, dither 0..2).
PostFxParams PostFX_GetParams(void);
void PostFX_SetPixelSize(float pixel_size);
void PostFX_SetColourLevels(float colour_levels);
void PostFX_SetDitherStrength(float dither_strength);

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
