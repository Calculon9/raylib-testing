/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE (implementation)
*
One file-local GraphicsSettings, read from and written to settings.json with cJSON (the same
read/parse/free flow as the tile catalogue). The values the window was created with are kept
separately so a restart-only change can be reported as pending.
*
**********************************************************************************************/
#include "system/graphics_settings.h"

#include "raylib.h"
#include "cJSON.h"
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "common/log.h"            // LOG_WARN

// JSON keys (one per option; the file is a flat object).
#define KEY_MSAA "msaa"
#define KEY_VSYNC "vsync"
#define KEY_FPS_CAP "fps_cap"

// Live settings, starting at the defaults used when there is no settings file.
static GraphicsSettings s_settings = {.msaa = true, .vsync = false, .fps_cap = 60};

// The restart-only values the window was created with (set by GraphicsSettings_ApplyWindowFlags).
static bool s_window_msaa = true;

// Clamp an FPS cap into range: 0 (unlimited) stays 0, anything else lies in [MIN, MAX].
static int ClampFpsCap(int fps_cap)
{
    if (fps_cap <= GRAPHICS_FPS_CAP_UNLIMITED)
    {
        return GRAPHICS_FPS_CAP_UNLIMITED;
    }
    if (fps_cap < GRAPHICS_FPS_CAP_MIN)
    {
        return GRAPHICS_FPS_CAP_MIN;
    }
    return (fps_cap > GRAPHICS_FPS_CAP_MAX) ? GRAPHICS_FPS_CAP_MAX : fps_cap;
}

// Write the live settings to settings.json. A failure is logged and otherwise ignored (the options still apply).
static void SaveSettings(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        return;
    }
    cJSON_AddBoolToObject(root, KEY_MSAA, s_settings.msaa);
    cJSON_AddBoolToObject(root, KEY_VSYNC, s_settings.vsync);
    cJSON_AddNumberToObject(root, KEY_FPS_CAP, s_settings.fps_cap);

    char *text = cJSON_Print(root); // Formatted, so the file is easy to read and edit by hand
    if (!text || !FS_WriteFileText(GRAPHICS_SETTINGS_PATH, text))
    {
        LOG_WARN("Cannot save graphics settings: %s\n", GRAPHICS_SETTINGS_PATH);
    }
    cJSON_free(text); // Safe on NULL
    cJSON_Delete(root);
}

void GraphicsSettings_Load(void)
{
    char *file_text = FS_ReadFileText(GRAPHICS_SETTINGS_PATH);
    if (!file_text)
    {
        return; // No file yet: keep the defaults (the file is written on the first change)
    }

    cJSON *root = cJSON_Parse(file_text);
    if (!cJSON_IsObject(root))
    {
        LOG_WARN("Invalid graphics settings, using defaults: %s\n", GRAPHICS_SETTINGS_PATH);
    }
    else
    {
        // Each key is optional and type-checked on its own, so one bad value does not discard the rest.
        const cJSON *msaa = cJSON_GetObjectItemCaseSensitive(root, KEY_MSAA);
        const cJSON *vsync = cJSON_GetObjectItemCaseSensitive(root, KEY_VSYNC);
        const cJSON *fps_cap = cJSON_GetObjectItemCaseSensitive(root, KEY_FPS_CAP);
        if (cJSON_IsBool(msaa))
        {
            s_settings.msaa = cJSON_IsTrue(msaa);
        }
        if (cJSON_IsBool(vsync))
        {
            s_settings.vsync = cJSON_IsTrue(vsync);
        }
        if (cJSON_IsNumber(fps_cap))
        {
            s_settings.fps_cap = ClampFpsCap(fps_cap->valueint);
        }
    }
    cJSON_Delete(root); // Safe on NULL
    FS_FreeFileText(file_text);
}

void GraphicsSettings_ApplyWindowFlags(void)
{
    // raylib reads these flags when it creates the window and its OpenGL context; MSAA cannot change afterwards.
    unsigned int flags = 0;
    if (s_settings.msaa)
    {
        flags |= FLAG_MSAA_4X_HINT;
    }
    if (s_settings.vsync)
    {
        flags |= FLAG_VSYNC_HINT;
    }
    SetConfigFlags(flags);
    s_window_msaa = s_settings.msaa;
}

void GraphicsSettings_ApplyLive(void)
{
    // raylib treats a target of 0 as "no limit".
    SetTargetFPS(s_settings.fps_cap);
}

const GraphicsSettings *GraphicsSettings_Get(void)
{
    return &s_settings;
}

void GraphicsSettings_SetMsaa(bool enabled)
{
    if (s_settings.msaa == enabled)
    {
        return;
    }
    s_settings.msaa = enabled; // Takes effect on the next run (see GraphicsSettings_RestartPending)
    SaveSettings();
}

void GraphicsSettings_SetVsync(bool enabled)
{
    if (s_settings.vsync == enabled)
    {
        return;
    }
    s_settings.vsync = enabled;
    // The VSync window state maps to the swap interval, which can change while the window is open.
    if (enabled)
    {
        SetWindowState(FLAG_VSYNC_HINT);
    }
    else
    {
        ClearWindowState(FLAG_VSYNC_HINT);
    }
    SaveSettings();
}

void GraphicsSettings_SetFpsCap(int fps_cap)
{
    fps_cap = ClampFpsCap(fps_cap);
    if (s_settings.fps_cap == fps_cap)
    {
        return;
    }
    s_settings.fps_cap = fps_cap;
    GraphicsSettings_ApplyLive();
    SaveSettings();
}

bool GraphicsSettings_RestartPending(void)
{
    return s_settings.msaa != s_window_msaa;
}
