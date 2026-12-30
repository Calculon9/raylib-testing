/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE
*
The player's graphics options, kept in one struct and persisted to settings.json in the user data folder
(filesystem/user_data.h, shared by every build, not beside the executable). Start-up order:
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

// The settings file name, inside the user data folder (filesystem/user_data.h), which every build shares.
#define GRAPHICS_SETTINGS_PATH "settings.json"

// Frames per second the cap may take; 0 means unlimited.
#define GRAPHICS_FPS_CAP_MIN 15
#define GRAPHICS_FPS_CAP_MAX 1000
#define GRAPHICS_FPS_CAP_UNLIMITED 0

// The thinnest an entity outline is drawn when zoomed out, in pixels (the "Min line" option).
#define GRAPHICS_MIN_LINE_WIDTH_MIN 1.0f
#define GRAPHICS_MIN_LINE_WIDTH_MAX 4.0f

// Play mode's mouse-look speed, a multiplier of its base rate (the "Look speed" option).
#define GRAPHICS_LOOK_SPEED_MIN 0.1f
#define GRAPHICS_LOOK_SPEED_MAX 5.0f
// The editor tools' settings (set from a tool's right-click card, system/ui/tool_options.h), kept in the same file. Each
// has a range and a default in one table (GraphicsSettings_ToolSettingInfo), so adding one is a row there and here.
typedef enum GraphicsToolSetting
{
    GRAPHICS_TOOL_NUDGE_STRENGTH = 0, // Speed (units / s) one nudge adds to a body
    GRAPHICS_TOOL_BLAST_RADIUS,       // Radius (world units) of a blast's sphere
    GRAPHICS_TOOL_BLAST_SPEED,        // Speed (units / s) a blast throws matter and bodies at
    GRAPHICS_TOOL_PAINT_RADIUS,       // Radius (in cells) of the matter paint brush's sphere
    GRAPHICS_TOOL_PAINT_DEPTH,        // How far (in cells) past the touched surface the brush's centre sits (cores)
    GRAPHICS_TOOL_PAINT_SURFACE,      // 1: the brush paints only cells on the surface (a skin one cell thick); 0: all
GRAPHICS_TOOL_PLAY_THIRD_PERSON,  // Play profile: 1: Play starts in third person; 0: first person
GRAPHICS_TOOL_PLAY_GIZMOS,        // Play profile: 1: the toolbar's gizmos stay visible while playing; 0: hidden
GRAPHICS_TOOL_PLAY_WALK_SPEED,    // Play profile: the walking speed (units / s)
GRAPHICS_TOOL_PLAY_EYE_HEIGHT,    // Play profile: the eye's height as a share of the body's top above its base
GRAPHICS_TOOL_PLAY_CROSSHAIR,     // Play profile: 1: a small crosshair marks the view's centre while playing; 0: none
GRAPHICS_TOOL_PLAY_CAMERA_DISTANCE, // Play profile: how far behind the pivot a third-person Play starts (units)
GRAPHICS_TOOL_PLAY_SHOULDER,      // Play profile: the third-person pivot's offset to the right of the head (units; negative = left)
GRAPHICS_TOOL_TRANSFORM_MOVE_SNAP, // Transform tool: the step a snapped move rounds to (world units)
GRAPHICS_TOOL_TRANSFORM_TURN_SNAP, // Transform tool: the step a snapped turn rounds to (degrees)
GRAPHICS_TOOL_TRANSFORM_SCALE_SNAP, // Transform tool: the step a snapped scale ratio rounds to
GRAPHICS_TOOL_TRANSFORM_SNAP,     // Transform tool: 1: drags snap without Ctrl (Ctrl then turns snapping off); 0: Ctrl snaps
GRAPHICS_TOOL_TRANSFORM_MEDIAN,   // Transform tool: 1: a group turns and scales about its median; 0: about the primary object
GRAPHICS_TOOL_TRANSFORM_CELLS,    // Transform tool: 1: a snapped move puts the object's bounds on the world's cell lines; 0: moves by the move snap step
GRAPHICS_TOOL_SETTING_COUNT
} GraphicsToolSetting;
// One tool setting's settings-file key, range and default.
typedef struct GraphicsToolSettingInfo
{
    const char *key; // Settings-file key
    float minimum;
    float maximum;
    float default_value;
} GraphicsToolSettingInfo;

// The window size the game opens with (the "Window" chips; restart to apply). FULLSCREEN is a borderless window the
// size of the monitor, so it fits a monitor of any resolution and alt-tabs instantly (no video mode change).
typedef enum GraphicsWindowMode
{
    GRAPHICS_WINDOW_1800X900 = 0, // The original window (default)
    GRAPHICS_WINDOW_1920X1080,    // Full HD window (taller than the work area of a 1080p monitor)
    GRAPHICS_WINDOW_FULLSCREEN,   // Borderless, the monitor's size
    GRAPHICS_WINDOW_MODE_COUNT
} GraphicsWindowMode;

typedef struct GraphicsSettings
{
    GraphicsWindowMode window_mode; // Window size the game opens with (restart to apply)
    bool msaa;                // 4x multisample anti-aliasing of the window (restart to apply)
    bool vsync;               // Wait for the display's refresh before showing a frame (live)
    int fps_cap;              // Target frames per second, GRAPHICS_FPS_CAP_UNLIMITED for none (live)
    int render_style;         // Global world render style (a style catalogue index; 0 = OFF), set from the STYLES tab chips (live)
    float render_scale;       // Resolution multiplier of OFF-style layers, 0.25 .. 2; 1 = native (live)
    float min_line_width;     // Floor of an entity outline's on-screen width, in pixels (live)
    int effects;              // Chosen effects preset (an effects catalogue index; 0 = OFF), set from the STYLES tab (live)
    float look_speed;         // Play mode's mouse-look speed, times its base rate (live; kept here as the one settings file)
    float tools[GRAPHICS_TOOL_SETTING_COUNT]; // The editor tools' settings, by GraphicsToolSetting (live)
} GraphicsSettings;

// Read settings.json into the live settings. A missing file, or a missing or invalid key, keeps the default for that
// option (1800 x 900 window, MSAA on, VSync off, 60 FPS, style OFF, effects OFF, render scale 1, min line 1, look speed
// 1). Call
// once, before GraphicsSettings_ApplyWindowFlags.
void GraphicsSettings_Load(void);

// Set the window-creation flags (window mode, MSAA, and VSync's starting state) and remember them as the running values.
// Call once, immediately before InitWindow.
void GraphicsSettings_ApplyWindowFlags(void);

// The size to pass to InitWindow for the window mode the window is being created with. FULLSCREEN gives 0 x 0, which
// raylib reads as "the monitor's size"; read the real size back with GetScreenWidth / GetScreenHeight afterwards.
void GraphicsSettings_WindowCreateSize(int *out_width, int *out_height);

// Apply the options that can change at run time (FPS cap, render style, effects, render scale). Call once after
// InitWindow and PostFX_Init.
void GraphicsSettings_ApplyLive(void);

// The live settings (read-only; change them with the setters below).
const GraphicsSettings *GraphicsSettings_Get(void);

// Setters. Each clamps its value, applies it at once when the option is live, and saves the file when it changed.
void GraphicsSettings_SetWindowMode(GraphicsWindowMode mode);
void GraphicsSettings_SetMsaa(bool enabled);
void GraphicsSettings_SetVsync(bool enabled);
void GraphicsSettings_SetFpsCap(int fps_cap);
// Apply a render style preset (PostFX_SetStyle) and remember it as the start-up style. A custom look (edited Pixel /
// Levels / Dither values) is not saved; the last preset is. The live effects become the style's own preset when it
// names one, else the chosen effects preset.
void GraphicsSettings_SetRenderStyle(int style);
// Apply an effects preset (PostFX_SetEffectsPreset) and remember it as the chosen one (kept across styles that name no
// preset of their own). Edited effects values are not saved; the last preset is.
void GraphicsSettings_SetEffects(int preset);
// Clamped to POSTFX_MIN_RENDER_SCALE .. POSTFX_MAX_RENDER_SCALE (see ClampRenderScale in graphics_settings.c).
void GraphicsSettings_SetRenderScale(float render_scale);
void GraphicsSettings_SetMinLineWidth(float min_line_width);
// Clamped to GRAPHICS_LOOK_SPEED_MIN .. GRAPHICS_LOOK_SPEED_MAX.
void GraphicsSettings_SetLookSpeed(float look_speed);
// A tool setting's key, range and default (NULL for an id out of range).
const GraphicsToolSettingInfo *GraphicsSettings_ToolSettingInfo(GraphicsToolSetting setting);
// Set a tool setting, clamped to its range (a non-number gives its default); saves when the value changes.
void GraphicsSettings_SetTool(GraphicsToolSetting setting, float value);
// True when a restart-only option differs from the value the window was created with (so the UI can say a restart is
// needed for it to take effect).
bool GraphicsSettings_RestartPending(void);

#endif // GRAPHICS_SETTINGS_H
