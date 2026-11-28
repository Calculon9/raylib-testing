/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE (implementation)
*
One file-local GraphicsSettings, read from and written to settings.json with cJSON (the same
read/parse/free flow as the tile catalogue). The values the window was created with are kept
separately so a restart-only change can be reported as pending. The render style and render
scale are applied through the post-process module, which stays the one owner of how layers draw;
this module only remembers the choices.
*
**********************************************************************************************/
#include "system/graphics_settings.h"

#include <math.h>
#include "raylib.h"
#include "cJSON.h"
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "common/log.h"            // LOG_WARN

// JSON keys (one per option; the file is a flat object).
#define KEY_MSAA "msaa"
#define KEY_VSYNC "vsync"
#define KEY_FPS_CAP "fps_cap"
#define KEY_RENDER_STYLE "render_style"
#define KEY_RENDER_SCALE "render_scale"
#define KEY_MIN_LINE_WIDTH "min_line_width"

// Live settings, starting at the defaults used when there is no settings file.
static GraphicsSettings s_settings = {.msaa = true,
                                      .vsync = false,
                                      .fps_cap = 60,
                                      .render_style = POSTFX_STYLE_NONE,
                                      .render_scale = 1.0f,
                                      .min_line_width = 1.0f};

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

// Snap a render scale to an offered step: 1 (off) or 2. Only whole 2x is offered because at a fractional scale a line
// covers a varying number of texels and the smooth shrink samples it at a varying offset, so lines look patchy. A
// value of 1.5 or more (an older settings file's 1.5 included) gives 2; a non-number gives 1.
static float SnapRenderScale(float render_scale)
{
    return (render_scale >= 1.5f) ? POSTFX_MAX_RENDER_SCALE : 1.0f; // NaN compares false, giving 1
}

// Clamp the minimum outline width into [MIN, MAX]; a non-number gives the minimum.
static float ClampMinLineWidth(float min_line_width)
{
    if (!isfinite(min_line_width))
    {
        return GRAPHICS_MIN_LINE_WIDTH_MIN;
    }
    return fminf(fmaxf(min_line_width, GRAPHICS_MIN_LINE_WIDTH_MIN), GRAPHICS_MIN_LINE_WIDTH_MAX);
}

// The settings-file name of a render style preset. The names are the per-world style names ("off", "16bit", "8bit"),
// whose ids are 1 + the preset, so the scene file and settings.json spell styles the same way.
static const char *RenderStyleName(PostFxStyle style)
{
    return PostFX_WorldStyleName((int)style + 1);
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
    cJSON_AddStringToObject(root, KEY_RENDER_STYLE, RenderStyleName(s_settings.render_style));
    cJSON_AddNumberToObject(root, KEY_RENDER_SCALE, s_settings.render_scale);
    cJSON_AddNumberToObject(root, KEY_MIN_LINE_WIDTH, s_settings.min_line_width);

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
        const cJSON *render_style = cJSON_GetObjectItemCaseSensitive(root, KEY_RENDER_STYLE);
        const cJSON *render_scale = cJSON_GetObjectItemCaseSensitive(root, KEY_RENDER_SCALE);
        const cJSON *min_line_width = cJSON_GetObjectItemCaseSensitive(root, KEY_MIN_LINE_WIDTH);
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
        // A style name maps to a world style id (1 + preset); "inherit" (id 0) or an unknown name keeps the default.
        int style_id = 0;
        if (cJSON_IsString(render_style) && PostFX_WorldStyleFromName(render_style->valuestring, &style_id) &&
            style_id > WORLD_STYLE_INHERIT)
        {
            s_settings.render_style = (PostFxStyle)(style_id - 1);
        }
        if (cJSON_IsNumber(render_scale))
        {
            s_settings.render_scale = SnapRenderScale((float)render_scale->valuedouble);
        }
        if (cJSON_IsNumber(min_line_width))
        {
            s_settings.min_line_width = ClampMinLineWidth((float)min_line_width->valuedouble);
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
    SetTargetFPS(s_settings.fps_cap); // raylib treats a target of 0 as "no limit"
    PostFX_SetStyle(s_settings.render_style);
    PostFX_SetRenderScale(s_settings.render_scale);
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
    SetTargetFPS(fps_cap);
    SaveSettings();
}

void GraphicsSettings_SetRenderStyle(PostFxStyle style)
{
    if (style < POSTFX_STYLE_NONE || style >= POSTFX_STYLE_COUNT)
    {
        style = POSTFX_STYLE_NONE;
    }
    // Always applied (clicking the active preset resets edited values to it), saved only when the preset changed.
    PostFX_SetStyle(style);
    if (s_settings.render_style != style)
    {
        s_settings.render_style = style;
        SaveSettings();
    }
}

void GraphicsSettings_SetRenderScale(float render_scale)
{
    render_scale = SnapRenderScale(render_scale);
    if (s_settings.render_scale == render_scale)
    {
        return;
    }
    s_settings.render_scale = render_scale;
    PostFX_SetRenderScale(render_scale);
    SaveSettings();
}

void GraphicsSettings_SetMinLineWidth(float min_line_width)
{
    min_line_width = ClampMinLineWidth(min_line_width);
    if (s_settings.min_line_width == min_line_width)
    {
        return;
    }
    s_settings.min_line_width = min_line_width; // Read by the renderer every frame
    SaveSettings();
}

bool GraphicsSettings_RestartPending(void)
{
    return s_settings.msaa != s_window_msaa;
}
