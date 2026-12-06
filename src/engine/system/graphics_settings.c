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
#include <string.h> // strcmp
#include "raylib.h"
#include "cJSON.h"
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "common/log.h"            // LOG_WARN
#include "system/post_process.h"   // PostFX_SetStyle / PostFX_SetRenderScale
#include "system/style_catalogue.h" // Style names <-> indices

// JSON keys (one per option; the file is a flat object).
#define KEY_MSAA "msaa"
#define KEY_VSYNC "vsync"
#define KEY_FPS_CAP "fps_cap"
#define KEY_RENDER_STYLE "render_style"
#define KEY_RENDER_SCALE "render_scale"
#define KEY_MIN_LINE_WIDTH "min_line_width"
#define KEY_CRT_LEGACY "crt" // Older files: one CRT switch, read as every CRT effect
#define KEY_CEL "cel"
#define KEY_CEL_BANDS "cel_bands"
#define KEY_WINDOW "window"
#define KEY_BLOOM "bloom"
#define KEY_BLOOM_STRENGTH "bloom_strength"
#define KEY_BLOOM_SIZE "bloom_size"
#define KEY_CUSTOM "custom"
#define KEY_CUSTOM_PARAMS "custom_params" // An array of GRAPHICS_CUSTOM_PARAMS numbers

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
                                      .crt_strength = {POSTFX_CRT_CURVE, POSTFX_CRT_SCANLINE, POSTFX_CRT_GRILLE,
                                                       POSTFX_CRT_VIGNETTE},
                                      .scanline_spacing = (int)POSTFX_CRT_SCANLINE_SPACING,
                                      .grille_width = (int)POSTFX_CRT_GRILLE_WIDTH,
                                      .cel = false,
                                      .cel_bands = 3,
                                      .bloom = false,
                                      .bloom_strength = 0.6f,
                                      .bloom_size = 2,
                                      .custom = false,
                                      .custom_params = {1.0f, 1.0f, 1.0f, 1.0f}};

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

// settings.json keys of each CRT effect (its switch and its strength) and its strength's maximum, indexed by
// GraphicsCrtPart.
static const char *const s_crt_keys[GRAPHICS_CRT_PART_COUNT] = {"crt_curve", "crt_scanlines", "crt_grille",
                                                                "crt_vignette"};
static const char *const s_crt_strength_keys[GRAPHICS_CRT_PART_COUNT] = {
    "crt_curve_strength", "crt_scanlines_strength", "crt_grille_strength", "crt_vignette_strength"};
static const float s_crt_strength_max[GRAPHICS_CRT_PART_COUNT] = {GRAPHICS_CRT_CURVE_MAX, GRAPHICS_CRT_SCANLINE_MAX,
                                                                  GRAPHICS_CRT_GRILLE_MAX, GRAPHICS_CRT_VIGNETTE_MAX};
#define KEY_SCANLINE_SPACING "scanline_spacing"
#define KEY_GRILLE_WIDTH "grille_width"

// Clamp a whole number into [minimum, maximum].
static int ClampInt(int value, int minimum, int maximum)
{
    return value < minimum ? minimum : (value > maximum ? maximum : value);
}

// Clamp a CRT effect's strength into 0 .. its maximum; a non-number gives 0.
static float ClampCrtStrength(GraphicsCrtPart part, float strength)
{
    return isfinite(strength) ? fminf(fmaxf(strength, 0.0f), s_crt_strength_max[part]) : 0.0f;
}

// Hand the CRT effects to the post-process pass: each on at its tuned strength, off at 0.
static void ApplyCrt(void)
{
    float strength[GRAPHICS_CRT_PART_COUNT];
    for (int part = 0; part < GRAPHICS_CRT_PART_COUNT; part++)
    {
        strength[part] = s_settings.crt[part] ? s_settings.crt_strength[part] : 0.0f;
    }
    PostFX_SetCrt((PostFxCrt){
        .curve = strength[GRAPHICS_CRT_CURVE],
        .scanline = strength[GRAPHICS_CRT_SCANLINES],
        .grille = strength[GRAPHICS_CRT_GRILLE],
        .vignette = strength[GRAPHICS_CRT_VIGNETTE],
        .scanline_spacing = (float)s_settings.scanline_spacing,
        .grille_width = (float)s_settings.grille_width,
    });
}

// Clamp a cel band count into [MIN, MAX].
static int ClampCelBands(int bands)
{
    return ClampInt(bands, GRAPHICS_CEL_BANDS_MIN, GRAPHICS_CEL_BANDS_MAX);
}

// Clamp a bloom strength into 0 .. 1; a non-number gives 0.
static float ClampBloomStrength(float strength)
{
    return isfinite(strength) ? fminf(fmaxf(strength, 0.0f), 1.0f) : 0.0f;
}

// Clamp a bloom size into [MIN, MAX].
static int ClampBloomSize(int size)
{
    return ClampInt(size, GRAPHICS_BLOOM_SIZE_MIN, GRAPHICS_BLOOM_SIZE_MAX);
}

// The settings-file name of a render style: its catalogue name, the same name the scene file uses.
static const char *RenderStyleName(int style)
{
    const RenderStyle *entry = StyleCatalogue_Get(style);
    return entry ? entry->name : "off";
}

// Write the live settings to settings.json. A failure is logged and otherwise ignored (the options still apply).
static void SaveSettings(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        return;
    }
    cJSON_AddStringToObject(root, KEY_WINDOW, s_window_modes[s_settings.window_mode].name);
    cJSON_AddBoolToObject(root, KEY_MSAA, s_settings.msaa);
    cJSON_AddBoolToObject(root, KEY_VSYNC, s_settings.vsync);
    cJSON_AddNumberToObject(root, KEY_FPS_CAP, s_settings.fps_cap);
    cJSON_AddStringToObject(root, KEY_RENDER_STYLE, RenderStyleName(s_settings.render_style));
    cJSON_AddNumberToObject(root, KEY_RENDER_SCALE, s_settings.render_scale);
    cJSON_AddNumberToObject(root, KEY_MIN_LINE_WIDTH, s_settings.min_line_width);
    for (int part = 0; part < GRAPHICS_CRT_PART_COUNT; part++)
    {
        cJSON_AddBoolToObject(root, s_crt_keys[part], s_settings.crt[part]);
        cJSON_AddNumberToObject(root, s_crt_strength_keys[part], s_settings.crt_strength[part]);
    }
    cJSON_AddNumberToObject(root, KEY_SCANLINE_SPACING, s_settings.scanline_spacing);
    cJSON_AddNumberToObject(root, KEY_GRILLE_WIDTH, s_settings.grille_width);
    cJSON_AddBoolToObject(root, KEY_CEL, s_settings.cel);
    cJSON_AddNumberToObject(root, KEY_CEL_BANDS, s_settings.cel_bands);
    cJSON_AddBoolToObject(root, KEY_BLOOM, s_settings.bloom);
    cJSON_AddNumberToObject(root, KEY_BLOOM_STRENGTH, s_settings.bloom_strength);
    cJSON_AddNumberToObject(root, KEY_BLOOM_SIZE, s_settings.bloom_size);
    cJSON_AddBoolToObject(root, KEY_CUSTOM, s_settings.custom);
    cJSON *custom_params = cJSON_AddArrayToObject(root, KEY_CUSTOM_PARAMS);
    for (int i = 0; custom_params && i < GRAPHICS_CUSTOM_PARAMS; i++)
    {
        cJSON_AddItemToArray(custom_params, cJSON_CreateNumber(s_settings.custom_params[i]));
    }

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
        const cJSON *crt_legacy = cJSON_GetObjectItemCaseSensitive(root, KEY_CRT_LEGACY);
        const cJSON *cel = cJSON_GetObjectItemCaseSensitive(root, KEY_CEL);
        const cJSON *cel_bands = cJSON_GetObjectItemCaseSensitive(root, KEY_CEL_BANDS);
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
        // A style is stored by name; an unknown name (a style removed from the catalogue) keeps the default.
        int style_index = cJSON_IsString(render_style) ? StyleCatalogue_FindByName(render_style->valuestring) : -1;
        if (style_index >= 0)
        {
            s_settings.render_style = style_index;
        }
        if (cJSON_IsNumber(render_scale))
        {
            s_settings.render_scale = ClampRenderScale((float)render_scale->valuedouble);
        }
        if (cJSON_IsNumber(min_line_width))
        {
            s_settings.min_line_width = ClampMinLineWidth((float)min_line_width->valuedouble);
        }
        // The older single switch sets every CRT effect; the per-effect keys (newer files) then override it.
        for (int part = 0; part < GRAPHICS_CRT_PART_COUNT; part++)
        {
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, s_crt_keys[part]);
            if (cJSON_IsBool(value))
            {
                s_settings.crt[part] = cJSON_IsTrue(value);
            }
            else if (cJSON_IsBool(crt_legacy))
            {
                s_settings.crt[part] = cJSON_IsTrue(crt_legacy);
            }
            const cJSON *strength = cJSON_GetObjectItemCaseSensitive(root, s_crt_strength_keys[part]);
            if (cJSON_IsNumber(strength))
            {
                s_settings.crt_strength[part] = ClampCrtStrength((GraphicsCrtPart)part, (float)strength->valuedouble);
            }
        }
        const cJSON *scanline_spacing = cJSON_GetObjectItemCaseSensitive(root, KEY_SCANLINE_SPACING);
        const cJSON *grille_width = cJSON_GetObjectItemCaseSensitive(root, KEY_GRILLE_WIDTH);
        if (cJSON_IsNumber(scanline_spacing))
        {
            s_settings.scanline_spacing =
                ClampInt(scanline_spacing->valueint, GRAPHICS_SCANLINE_SPACING_MIN, GRAPHICS_SCANLINE_SPACING_MAX);
        }
        if (cJSON_IsNumber(grille_width))
        {
            s_settings.grille_width =
                ClampInt(grille_width->valueint, GRAPHICS_GRILLE_WIDTH_MIN, GRAPHICS_GRILLE_WIDTH_MAX);
        }
        if (cJSON_IsBool(cel))
        {
            s_settings.cel = cJSON_IsTrue(cel);
        }
        if (cJSON_IsNumber(cel_bands))
        {
            s_settings.cel_bands = ClampCelBands(cel_bands->valueint);
        }
        const cJSON *bloom = cJSON_GetObjectItemCaseSensitive(root, KEY_BLOOM);
        const cJSON *bloom_strength = cJSON_GetObjectItemCaseSensitive(root, KEY_BLOOM_STRENGTH);
        if (cJSON_IsBool(bloom))
        {
            s_settings.bloom = cJSON_IsTrue(bloom);
        }
        if (cJSON_IsNumber(bloom_strength))
        {
            s_settings.bloom_strength = ClampBloomStrength((float)bloom_strength->valuedouble);
        }
        const cJSON *bloom_size = cJSON_GetObjectItemCaseSensitive(root, KEY_BLOOM_SIZE);
        if (cJSON_IsNumber(bloom_size))
        {
            s_settings.bloom_size = ClampBloomSize(bloom_size->valueint);
        }
        const cJSON *custom = cJSON_GetObjectItemCaseSensitive(root, KEY_CUSTOM);
        if (cJSON_IsBool(custom))
        {
            s_settings.custom = cJSON_IsTrue(custom);
        }
        // Each tuning value is read on its own: a missing or non-number entry keeps its default.
        const cJSON *custom_params = cJSON_GetObjectItemCaseSensitive(root, KEY_CUSTOM_PARAMS);
        for (int i = 0; cJSON_IsArray(custom_params) && i < GRAPHICS_CUSTOM_PARAMS; i++)
        {
            const cJSON *value = cJSON_GetArrayItem(custom_params, i);
            if (cJSON_IsNumber(value) && isfinite(value->valuedouble))
            {
                s_settings.custom_params[i] = (float)value->valuedouble;
            }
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
    PostFX_SetRenderScale(s_settings.render_scale);
    ApplyCrt();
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
    PostFX_SetStyle(style);
    if (s_settings.render_style != style)
    {
        s_settings.render_style = style;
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

void GraphicsSettings_SetCrtPart(GraphicsCrtPart part, bool enabled)
{
    if (part < 0 || part >= GRAPHICS_CRT_PART_COUNT || s_settings.crt[part] == enabled)
    {
        return;
    }
    s_settings.crt[part] = enabled;
    ApplyCrt();
    SaveSettings();
}

void GraphicsSettings_SetCrtStrength(GraphicsCrtPart part, float strength)
{
    if (part < 0 || part >= GRAPHICS_CRT_PART_COUNT)
    {
        return;
    }
    strength = ClampCrtStrength(part, strength);
    if (s_settings.crt_strength[part] == strength)
    {
        return;
    }
    s_settings.crt_strength[part] = strength;
    ApplyCrt();
    SaveSettings();
}

void GraphicsSettings_SetScanlineSpacing(int spacing)
{
    spacing = ClampInt(spacing, GRAPHICS_SCANLINE_SPACING_MIN, GRAPHICS_SCANLINE_SPACING_MAX);
    if (s_settings.scanline_spacing == spacing)
    {
        return;
    }
    s_settings.scanline_spacing = spacing;
    ApplyCrt();
    SaveSettings();
}

void GraphicsSettings_SetGrilleWidth(int width)
{
    width = ClampInt(width, GRAPHICS_GRILLE_WIDTH_MIN, GRAPHICS_GRILLE_WIDTH_MAX);
    if (s_settings.grille_width == width)
    {
        return;
    }
    s_settings.grille_width = width;
    ApplyCrt();
    SaveSettings();
}

void GraphicsSettings_SetCel(bool enabled)
{
    if (s_settings.cel == enabled)
    {
        return;
    }
    s_settings.cel = enabled; // Read by the renderer every frame (GraphicsSettings_ActiveCelBands)
    SaveSettings();
}

void GraphicsSettings_SetCelBands(int bands)
{
    bands = ClampCelBands(bands);
    if (s_settings.cel_bands == bands)
    {
        return;
    }
    s_settings.cel_bands = bands;
    SaveSettings();
}

int GraphicsSettings_ActiveCelBands(void)
{
    return s_settings.cel ? s_settings.cel_bands : 0;
}

void GraphicsSettings_SetBloom(bool enabled)
{
    if (s_settings.bloom == enabled)
    {
        return;
    }
    s_settings.bloom = enabled; // Read by the frame every draw (GraphicsSettings_ActiveBloomStrength)
    SaveSettings();
}

void GraphicsSettings_SetBloomStrength(float strength)
{
    strength = ClampBloomStrength(strength);
    if (s_settings.bloom_strength == strength)
    {
        return;
    }
    s_settings.bloom_strength = strength;
    SaveSettings();
}

void GraphicsSettings_SetBloomSize(int size)
{
    size = ClampBloomSize(size);
    if (s_settings.bloom_size == size)
    {
        return;
    }
    s_settings.bloom_size = size; // Read by the frame every draw
    SaveSettings();
}

void GraphicsSettings_SetCustom(bool enabled)
{
    if (s_settings.custom == enabled)
    {
        return;
    }
    s_settings.custom = enabled; // Read by the frame every draw
    SaveSettings();
}

void GraphicsSettings_SetCustomParam(int index, float value)
{
    if (index < 0 || index >= GRAPHICS_CUSTOM_PARAMS || !isfinite(value) || s_settings.custom_params[index] == value)
    {
        return;
    }
    s_settings.custom_params[index] = value;
    SaveSettings();
}

float GraphicsSettings_ActiveBloomStrength(void)
{
    return s_settings.bloom ? s_settings.bloom_strength : 0.0f;
}

bool GraphicsSettings_RestartPending(void)
{
    return s_settings.msaa != s_window_msaa || s_settings.window_mode != s_window_mode;
}
