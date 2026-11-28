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

// Selectable render-style presets. NONE turns the pass off (zero overhead, output identical to
// drawing straight to the screen).
typedef enum PostFxStyle
{
    POSTFX_STYLE_NONE = 0,
    POSTFX_STYLE_16BIT, // Chunky pixels, ~512 colours (Mega Drive / SNES-like), light dithering
    POSTFX_STYLE_8BIT,  // Larger pixels, 64 colours, stronger dither
    POSTFX_STYLE_COUNT,
    POSTFX_STYLE_CUSTOM = POSTFX_STYLE_COUNT // Reported by PostFX_GetStyle when params match no preset
} PostFxStyle;

// The live, editable effect parameters (sent to the shader as uniforms each frame).
typedef struct PostFxParams
{
    float pixel_size;      // Window pixels per retro pixel, whole numbers (1 = full resolution)
    float colour_levels;   // Levels per colour channel (8 -> 512 colours); <= 1 disables quantising
    float dither_strength; // Ordered (Bayer) dither amount, 0 = off, ~1 = one full level of noise
} PostFxParams;

// Load the shader. Call once after InitWindow. Safe to call again (no-op if already loaded).
void PostFX_Init(void);

// Release the shader and render texture. Call before CloseWindow.
void PostFX_Shutdown(void);

// Apply a preset: NONE disables the pass; any other preset copies its values into the live
// parameters and enables it. Out-of-range values are treated as NONE.
void PostFX_SetStyle(PostFxStyle style);

// The preset after the current one (wraps around, NONE included); from a custom look, NONE. The style hotkey applies it
// through GraphicsSettings_SetRenderStyle, so the choice is saved.
PostFxStyle PostFX_NextStyle(void);

// Supersampling of layers that have no retro style (OFF): 1 draws them straight to the screen; above 1 (at most
// POSTFX_MAX_RENDER_SCALE) they are drawn into a target that many times the region's size and scaled back down with
// smooth filtering, which anti-aliases every edge (lines, polygons, texture borders) at the cost of render_scale^2 the
// pixels. The target is not multisampled, so this replaces the window's MSAA for those layers. Whole scales resample
// cleanly (at 2x each window pixel is the mean of four texels); the settings only offer 2. Retro layers are unaffected
// (they are pixelated on purpose).
#define POSTFX_MAX_RENDER_SCALE 2.0f
void PostFX_SetRenderScale(float render_scale);

// The preset whose values the live parameters currently equal, NONE while disabled, or CUSTOM when
// enabled with values that match no preset.
PostFxStyle PostFX_GetStyle(void);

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
// PostFxStyle selects that preset for the world: 1 = OFF, 2 = 16-BIT, 3 = 8-BIT. The editable global style (the Visual panel)
// is what an inheriting world uses.
#define WORLD_STYLE_INHERIT 0
#define WORLD_STYLE_COUNT (1 + POSTFX_STYLE_COUNT)

// Name of a world style id ("inherit", "off", "16bit", "8bit"), or NULL when out of range. Used by the scene file.
const char *PostFX_WorldStyleName(int style_id);

// The id of a world style name (the same names, lower case). Returns false when the name is unknown.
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
