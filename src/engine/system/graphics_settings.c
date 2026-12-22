/**********************************************************************************************
*
GRAPHICS SETTINGS MODULE (implementation)
*
One file-local GraphicsSettings, read from and written to settings.json with cJSON (the same
read/parse/free flow as the tile catalogue). The values the window was created with are kept
separately so a restart-only change can be reported as pending. The render style, effects preset
and render scale are applied through the post-process module, which stays the one owner of how
layers draw; this module only remembers the choices.
*
**********************************************************************************************/
#include "system/graphics_settings.h"

#include <math.h>
#include <string.h> // strcmp
#include "raylib.h"
#include "cJSON.h"
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "common/log.h"            // LOG_WARN
#include "system/post_process.h"   // PostFX_SetStyle / PostFX_SetEffectsPreset / PostFX_SetRenderScale
#include "system/style_catalogue.h" // Style and effects preset names <-> indices

// JSON keys (one per option; the file is a flat object).
#define KEY_MSAA "msaa"
#define KEY_VSYNC "vsync"
#define KEY_FPS_CAP "fps_cap"
#define KEY_RENDER_STYLE "render_style"
#define KEY_EFFECTS "effects"
#define KEY_RENDER_SCALE "render_scale"
#define KEY_MIN_LINE_WIDTH "min_line_width"
#define KEY_LOOK_SPEED "look_speed"
#define KEY_NUDGE_STRENGTH "nudge_strength"
#define KEY_WINDOW "window"

// Each window mode's settings-file name and InitWindow size (0 x 0 = the monitor's size), indexed by GraphicsWindowMode.
static const struct
{
    const char *name;
    int width;
    int height;
} s_window_modes[GRAPHICS_WINDOW_MODE_COUNT] = {
    {"1800x900", 1800, 900},
    {"1920x1080", 1920, 1080},
    {"fullscreen", 0, 0},
};

// Live settings, starting at the defaults used when there is no settings file.
static GraphicsSettings s_settings = {.window_mode = GRAPHICS_WINDOW_1800X900,
                                      .msaa = true,
                                      .vsync = false,
                                      .fps_cap = 60,
                                      .render_style = POSTFX_STYLE_OFF,
                                      .render_scale = 1.0f,
                                      .min_line_width = 1.0f,
                                      .effects = STYLE_INDEX_OFF,
                                      .look_speed = 1.0f,
                                      .nudge_strength = GRAPHICS_NUDGE_STRENGTH_DEFAULT};

// The restart-only values the window was created with (set by GraphicsSettings_ApplyWindowFlags).
static bool s_window_msaa = true;
static GraphicsWindowMode s_window_mode = GRAPHICS_WINDOW_1800X900;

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

// Clamp a render scale into [POSTFX_MIN_RENDER_SCALE, POSTFX_MAX_RENDER_SCALE]; a non-number gives 1 (native). Fractional
// values are allowed, though between whole scales a line covers a varying number of texels and can look slightly uneven.
static float ClampRenderScale(float render_scale)
{
    if (!isfinite(render_scale))
    {
        return 1.0f;
    }
    return fminf(fmaxf(render_scale, POSTFX_MIN_RENDER_SCALE), POSTFX_MAX_RENDER_SCALE);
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

// Clamp the look speed into [MIN, MAX]; a non-number gives 1 (the base rate).
static float ClampLookSpeed(float look_speed)
{
    if (!isfinite(look_speed))
    {
        return 1.0f;
    }
    return fminf(fmaxf(look_speed, GRAPHICS_LOOK_SPEED_MIN), GRAPHICS_LOOK_SPEED_MAX);
}
// Clamp the Nudge strength into [MIN, MAX]; a non-number gives the default.
static float ClampNudgeStrength(float nudge_strength)
{
    if (!isfinite(nudge_strength))
    {
        return GRAPHICS_NUDGE_STRENGTH_DEFAULT;
    }
    return fminf(fmaxf(nudge_strength, GRAPHICS_NUDGE_STRENGTH_MIN), GRAPHICS_NUDGE_STRENGTH_MAX);
}

// Apply the live effects for the chosen style: the style's own preset when it names one, else the chosen preset.
static void ApplyEffects(void)
{
    const RenderStyle *style = StyleCatalogue_Get(s_settings.render_style);
    bool own = style && style->effects != STYLE_EFFECTS_NONE;
    PostFX_SetEffectsPreset(own ? style->effects - 1 : s_settings.effects);
}

// Write the live settings to settings.json. A failure is logged and otherwise ignored (the options still apply).
static void SaveSettings(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        return;
    }
    // A style and an effects preset are stored by name, the same names the catalogue file uses.
    const RenderStyle *style = StyleCatalogue_Get(s_settings.render_style);
    const EffectsPreset *effects = EffectsCatalogue_Get(s_settings.effects);
    cJSON_AddStringToObject(root, KEY_WINDOW, s_window_modes[s_settings.window_mode].name);
    cJSON_AddBoolToObject(root, KEY_MSAA, s_settings.msaa);
    cJSON_AddBoolToObject(root, KEY_VSYNC, s_settings.vsync);
    cJSON_AddNumberToObject(root, KEY_FPS_CAP, s_settings.fps_cap);
    cJSON_AddStringToObject(root, KEY_RENDER_STYLE, style ? style->name : "off");
    cJSON_AddStringToObject(root, KEY_EFFECTS, effects ? effects->name : "off");
    cJSON_AddNumberToObject(root, KEY_RENDER_SCALE, s_settings.render_scale);
    cJSON_AddNumberToObject(root, KEY_MIN_LINE_WIDTH, s_settings.min_line_width);
    cJSON_AddNumberToObject(root, KEY_LOOK_SPEED, s_settings.look_speed);
    cJSON_AddNumberToObject(root, KEY_NUDGE_STRENGTH, s_settings.nudge_strength);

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
        const cJSON *effects = cJSON_GetObjectItemCaseSensitive(root, KEY_EFFECTS);
        const cJSON *render_scale = cJSON_GetObjectItemCaseSensitive(root, KEY_RENDER_SCALE);
        const cJSON *min_line_width = cJSON_GetObjectItemCaseSensitive(root, KEY_MIN_LINE_WIDTH);
        const cJSON *look_speed = cJSON_GetObjectItemCaseSensitive(root, KEY_LOOK_SPEED);
        const cJSON *nudge_strength = cJSON_GetObjectItemCaseSensitive(root, KEY_NUDGE_STRENGTH);
        const cJSON *window = cJSON_GetObjectItemCaseSensitive(root, KEY_WINDOW);
        // The window mode is stored by name; an unknown name keeps the default.
        for (int mode = 0; cJSON_IsString(window) && mode < GRAPHICS_WINDOW_MODE_COUNT; mode++)
        {
            if (!strcmp(window->valuestring, s_window_modes[mode].name))
            {
                s_settings.window_mode = (GraphicsWindowMode)mode;
            }
        }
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
        // A style or preset is stored by name; an unknown name (one removed from the catalogue) keeps the default.
        int style_index = cJSON_IsString(render_style) ? StyleCatalogue_FindByName(render_style->valuestring) : -1;
        if (style_index >= 0)
        {
            s_settings.render_style = style_index;
        }
        int effects_index = cJSON_IsString(effects) ? EffectsCatalogue_FindByName(effects->valuestring) : -1;
        if (effects_index >= 0)
        {
            s_settings.effects = effects_index;
        }
        if (cJSON_IsNumber(render_scale))
        {
            s_settings.render_scale = ClampRenderScale((float)render_scale->valuedouble);
        }
        if (cJSON_IsNumber(min_line_width))
        {
            s_settings.min_line_width = ClampMinLineWidth((float)min_line_width->valuedouble);
        }
        if (cJSON_IsNumber(look_speed))
        {
            s_settings.look_speed = ClampLookSpeed((float)look_speed->valuedouble);
        }
        if (cJSON_IsNumber(nudge_strength))
        {
            s_settings.nudge_strength = ClampNudgeStrength((float)nudge_strength->valuedouble);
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
    // Borderless fullscreen: an undecorated window the monitor's size (see GraphicsSettings_WindowCreateSize). raylib
    // centres a new window, which puts a monitor-sized one at the monitor's corner, and Windows treats a borderless
    // window that covers the whole monitor as fullscreen (the taskbar stays behind it).
    if (s_settings.window_mode == GRAPHICS_WINDOW_FULLSCREEN)
    {
        flags |= FLAG_WINDOW_UNDECORATED;
    }
    SetConfigFlags(flags);
    s_window_msaa = s_settings.msaa;
    s_window_mode = s_settings.window_mode;
}

void GraphicsSettings_WindowCreateSize(int *out_width, int *out_height)
{
    *out_width = s_window_modes[s_window_mode].width;
    *out_height = s_window_modes[s_window_mode].height;
}

void GraphicsSettings_ApplyLive(void)
{
    SetTargetFPS(s_settings.fps_cap); // raylib treats a target of 0 as "no limit"
    PostFX_SetStyle(s_settings.render_style);
    ApplyEffects();
    PostFX_SetRenderScale(s_settings.render_scale);
}

const GraphicsSettings *GraphicsSettings_Get(void)
{
    return &s_settings;
}

void GraphicsSettings_SetWindowMode(GraphicsWindowMode mode)
{
    if (mode < 0 || mode >= GRAPHICS_WINDOW_MODE_COUNT || s_settings.window_mode == mode)
    {
        return;
    }
    s_settings.window_mode = mode; // Takes effect on the next run (see GraphicsSettings_RestartPending)
    SaveSettings();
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

void GraphicsSettings_SetRenderStyle(int style)
{
    if (!StyleCatalogue_Get(style))
    {
        style = POSTFX_STYLE_OFF;
    }
    // Always applied (clicking the active preset resets edited values to it), saved only when the preset changed.
    bool changed = s_settings.render_style != style;
    s_settings.render_style = style;
    PostFX_SetStyle(style);
    ApplyEffects();
    if (changed)
    {
        SaveSettings();
    }
}

void GraphicsSettings_SetEffects(int preset)
{
    if (!EffectsCatalogue_Get(preset))
    {
        preset = STYLE_INDEX_OFF;
    }
    // Always applied (clicking the active preset resets edited values to it), saved only when the preset changed.
    bool changed = s_settings.effects != preset;
    s_settings.effects = preset;
    PostFX_SetEffectsPreset(preset);
    if (changed)
    {
        SaveSettings();
    }
}

void GraphicsSettings_SetRenderScale(float render_scale)
{
    render_scale = ClampRenderScale(render_scale);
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

void GraphicsSettings_SetLookSpeed(float look_speed)
{
    look_speed = ClampLookSpeed(look_speed);
    if (s_settings.look_speed == look_speed)
    {
        return;
    }
    s_settings.look_speed = look_speed; // Read by play mode every frame
    SaveSettings();
}

void GraphicsSettings_SetNudgeStrength(float nudge_strength)
{
    nudge_strength = ClampNudgeStrength(nudge_strength);
    if (s_settings.nudge_strength == nudge_strength)
    {
        return;
    }
    s_settings.nudge_strength = nudge_strength; // Read by the Nudge tool on every click
    SaveSettings();
}

bool GraphicsSettings_RestartPending(void)
{
    return s_settings.msaa != s_window_msaa || s_settings.window_mode != s_window_mode;
}
