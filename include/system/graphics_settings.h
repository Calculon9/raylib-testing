/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE
*
The player's graphics options, kept in one struct and persisted to settings.json beside the
executable (resolved against the working directory, like resources/). Start-up order:
GraphicsSettings_Load, then GraphicsSettings_ApplyWindowFlags BEFORE InitWindow (options that are
fixed when the window is created, such as MSAA), then GraphicsSettings_ApplyLive AFTER it and after
PostFX_Init (options that can change at any time: VSync, the FPS cap, the render style and render
scale). Each setter saves the file when the value changes; live options also take effect at once,
restart-only options on the next run.
*
**********************************************************************************************/
#ifndef GRAPHICS_SETTINGS_H
#define GRAPHICS_SETTINGS_H

#include <stdbool.h>

// Where the settings are saved (relative to the working directory, i.e. beside the executable).
#define GRAPHICS_SETTINGS_PATH "settings.json"

// Frames per second the cap may take; 0 means unlimited.
#define GRAPHICS_FPS_CAP_MIN 15
#define GRAPHICS_FPS_CAP_MAX 1000
#define GRAPHICS_FPS_CAP_UNLIMITED 0

// The thinnest an entity outline is drawn when zoomed out, in pixels (the "Min line" option).
#define GRAPHICS_MIN_LINE_WIDTH_MIN 1.0f
#define GRAPHICS_MIN_LINE_WIDTH_MAX 4.0f

// The CRT effects, toggled one by one (EFFECTS tab); see PostFxCrt for what each does.
typedef enum GraphicsCrtPart
{
    GRAPHICS_CRT_CURVE = 0,
    GRAPHICS_CRT_SCANLINES,
    GRAPHICS_CRT_GRILLE,
    GRAPHICS_CRT_VIGNETTE,
    GRAPHICS_CRT_PART_COUNT
} GraphicsCrtPart;

// The highest strength each CRT effect may be tuned to (EFFECTS tab), indexed by GraphicsCrtPart; the lowest is 0.
#define GRAPHICS_CRT_CURVE_MAX 0.5f
#define GRAPHICS_CRT_SCANLINE_MAX 1.0f
#define GRAPHICS_CRT_GRILLE_MAX 0.5f
#define GRAPHICS_CRT_VIGNETTE_MAX 4.0f

// Scanline spacing (window rows from one scanline to the next) and grille column width (window pixels).
#define GRAPHICS_SCANLINE_SPACING_MIN 2
#define GRAPHICS_SCANLINE_SPACING_MAX 8
#define GRAPHICS_GRILLE_WIDTH_MIN 1
#define GRAPHICS_GRILLE_WIDTH_MAX 4

// The window size the game opens with (the "Window" chips; restart to apply). FULLSCREEN is a borderless window the
// size of the monitor, so it fits a monitor of any resolution and alt-tabs instantly (no video mode change).
typedef enum GraphicsWindowMode
{
    GRAPHICS_WINDOW_1800X900 = 0, // The original window (default)
    GRAPHICS_WINDOW_1920X1080,    // Full HD window (taller than the work area of a 1080p monitor)
    GRAPHICS_WINDOW_FULLSCREEN,   // Borderless, the monitor's size
    GRAPHICS_WINDOW_MODE_COUNT
} GraphicsWindowMode;

// Bloom size (the "Bloom size" field): blur passes. Each widens the glow by sqrt(passes / previous), so 1 is about 14 px
// of blur width (sigma) at the screen and 6 about 34 px; the glow reaches about 2 to 3 times that past a bright edge.
#define GRAPHICS_BLOOM_SIZE_MIN 1
#define GRAPHICS_BLOOM_SIZE_MAX 6

// Tuning values of the custom filter (P1 .. P4), the same count as CUSTOM_FILTER_PARAMS.
#define GRAPHICS_CUSTOM_PARAMS 4

// Cel shading tones (the "Cel bands" field).
#define GRAPHICS_CEL_BANDS_MIN 2
#define GRAPHICS_CEL_BANDS_MAX 8

typedef struct GraphicsSettings
{
    GraphicsWindowMode window_mode; // Window size the game opens with (restart to apply)
    bool msaa;                // 4x multisample anti-aliasing of the window (restart to apply)
    bool vsync;               // Wait for the display's refresh before showing a frame (live)
    int fps_cap;              // Target frames per second, GRAPHICS_FPS_CAP_UNLIMITED for none (live)
    int render_style;         // Global world render style (a style catalogue index; 0 = OFF), set from the STYLES tab chips (live)
    float render_scale;       // Resolution multiplier of OFF-style layers, 0.25 .. 2; 1 = native (live)
    float min_line_width;     // Floor of an entity outline's on-screen width, in pixels (live)
    bool crt[GRAPHICS_CRT_PART_COUNT]; // Each CRT effect on the world layer, on top of any style (live)
    float crt_strength[GRAPHICS_CRT_PART_COUNT]; // Each CRT effect's strength while it is on, 0 .. its maximum (kept while off)
    int scanline_spacing;     // Window rows from one scanline to the next, GRAPHICS_SCANLINE_SPACING_MIN .. MAX
    int grille_width;         // Window pixels per grille column, GRAPHICS_GRILLE_WIDTH_MIN .. MAX
    bool cel;                 // Cel shading of solids (live)
    int cel_bands;            // Tones when cel shading is on, GRAPHICS_CEL_BANDS_MIN .. MAX (kept while it is off)
    bool bloom;               // Bright parts of the world glow into their surroundings (live; system/bloom.h)
    float bloom_strength;     // How strongly, 0 .. 1 (kept while bloom is off)
    int bloom_size;           // How far the glow spreads: blur passes, GRAPHICS_BLOOM_SIZE_MIN .. MAX (width grows as sqrt)
    bool custom;              // Your own filter (resources/shaders/custom.fs) over the world (live; system/custom_filter.h)
    float custom_params[GRAPHICS_CUSTOM_PARAMS]; // Its tuning values P1 .. P4 (the shader's uParams), any finite number
} GraphicsSettings;

// Read settings.json into the live settings. A missing file, or a missing or invalid key, keeps the default for that
// option (1800 x 900 window, MSAA on, VSync off, 60 FPS, style OFF, render scale 1, min line 1, CRT effects off at the
// POSTFX_CRT_* strengths, scanlines every 3 rows, 1 px grille columns, cel off, 3 bands,
// bloom off at strength 0.6, size 2, custom filter off with every value 1). Call once, before
// GraphicsSettings_ApplyWindowFlags.
void GraphicsSettings_Load(void);

// Set the window-creation flags (window mode, MSAA, and VSync's starting state) and remember them as the running values.
// Call once, immediately before InitWindow.
void GraphicsSettings_ApplyWindowFlags(void);

// The size to pass to InitWindow for the window mode the window is being created with. FULLSCREEN gives 0 x 0, which
// raylib reads as "the monitor's size"; read the real size back with GetScreenWidth / GetScreenHeight afterwards.
void GraphicsSettings_WindowCreateSize(int *out_width, int *out_height);

// Apply the options that can change at run time (FPS cap, render style, render scale, CRT effects). Call once after InitWindow and
// PostFX_Init.
void GraphicsSettings_ApplyLive(void);

// The live settings (read-only; change them with the setters below).
const GraphicsSettings *GraphicsSettings_Get(void);

// Setters. Each clamps its value, applies it at once when the option is live, and saves the file when it changed.
void GraphicsSettings_SetWindowMode(GraphicsWindowMode mode);
void GraphicsSettings_SetMsaa(bool enabled);
void GraphicsSettings_SetVsync(bool enabled);
void GraphicsSettings_SetFpsCap(int fps_cap);
// Apply a render style preset (PostFX_SetStyle) and remember it as the start-up style. A custom look (edited Pixel /
// Levels / Dither values) is not saved; the last preset is.
void GraphicsSettings_SetRenderStyle(int style);
// Clamped to POSTFX_MIN_RENDER_SCALE .. POSTFX_MAX_RENDER_SCALE (see ClampRenderScale in graphics_settings.c).
void GraphicsSettings_SetRenderScale(float render_scale);
void GraphicsSettings_SetMinLineWidth(float min_line_width);
// The effects, independent of the render style (Bottom panel, EFFECTS tab).
void GraphicsSettings_SetCrtPart(GraphicsCrtPart part, bool enabled);
// Clamped to 0 .. the effect's GRAPHICS_CRT_*_MAX.
void GraphicsSettings_SetCrtStrength(GraphicsCrtPart part, float strength);
// Clamped to GRAPHICS_SCANLINE_SPACING_MIN .. MAX and GRAPHICS_GRILLE_WIDTH_MIN .. MAX.
void GraphicsSettings_SetScanlineSpacing(int spacing);
void GraphicsSettings_SetGrilleWidth(int width);
void GraphicsSettings_SetCel(bool enabled);
void GraphicsSettings_SetCelBands(int bands);
void GraphicsSettings_SetBloom(bool enabled);
// Clamped to 0 .. 1.
void GraphicsSettings_SetBloomStrength(float strength);
// Clamped to GRAPHICS_BLOOM_SIZE_MIN .. MAX.
void GraphicsSettings_SetBloomSize(int size);
void GraphicsSettings_SetCustom(bool enabled);
// Tuning value `index` (0 .. GRAPHICS_CUSTOM_PARAMS - 1) of the custom filter; a non-finite value is ignored.
void GraphicsSettings_SetCustomParam(int index, float value);

// The cel shading band count the renderer uses: 0 (smooth shading) while cel shading is off, else cel_bands.
int GraphicsSettings_ActiveCelBands(void);

// The bloom strength the renderer uses: 0 (no bloom) while bloom is off, else bloom_strength.
float GraphicsSettings_ActiveBloomStrength(void);

// True when a restart-only option differs from the value the window was created with (so the UI can say a restart is
// needed for it to take effect).
bool GraphicsSettings_RestartPending(void);

#endif // GRAPHICS_SETTINGS_H
