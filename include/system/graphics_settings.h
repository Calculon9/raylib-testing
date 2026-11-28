/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE
*
The player's graphics options, kept in one struct and persisted to settings.json beside the
executable (resolved against the working directory, like resources/). Start-up order:
GraphicsSettings_Load, then GraphicsSettings_ApplyWindowFlags BEFORE InitWindow (options that are
fixed when the window is created, such as MSAA), then GraphicsSettings_ApplyLive AFTER it (options
that can change at any time, such as VSync and the FPS cap). Each setter saves the file when the
value changes; live options also take effect at once, restart-only options on the next run.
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

typedef struct GraphicsSettings
{
    bool msaa;   // 4x multisample anti-aliasing of the window (restart to apply)
    bool vsync;  // Wait for the display's refresh before showing a frame (live)
    int fps_cap; // Target frames per second, GRAPHICS_FPS_CAP_UNLIMITED for none (live)
} GraphicsSettings;

// Read settings.json into the live settings. A missing file, or a missing or invalid key, keeps the default for that
// option (MSAA on, VSync off, 60 FPS). Call once, before GraphicsSettings_ApplyWindowFlags.
void GraphicsSettings_Load(void);

// Set the window-creation flags (MSAA, and VSync's starting state) and remember them as the running values. Call once,
// immediately before InitWindow.
void GraphicsSettings_ApplyWindowFlags(void);

// Apply the options that can change at run time (the FPS cap). Call once after InitWindow.
void GraphicsSettings_ApplyLive(void);

// The live settings (read-only; change them with the setters below).
const GraphicsSettings *GraphicsSettings_Get(void);

// Setters. Each clamps its value, applies it at once when the option is live, and saves the file when it changed.
void GraphicsSettings_SetMsaa(bool enabled);
void GraphicsSettings_SetVsync(bool enabled);
void GraphicsSettings_SetFpsCap(int fps_cap);

// True when a restart-only option differs from the value the window was created with (so the UI can say a restart is
// needed for it to take effect).
bool GraphicsSettings_RestartPending(void);

#endif // GRAPHICS_SETTINGS_H
