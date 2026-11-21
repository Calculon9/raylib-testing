/**********************************************************************************************
*
UTILITY PANEL SYSTEM MODULE (implementation)
*
Loads utility_panel.xml (PERF / STYLE / STATS / LOG tabs; LOG holds one toggle chip per log level) and mounts it on the utility viewport through the
shared panel builder. The three read-only fields (Mem / Fps / Ftime) are bound to BIND_STRING query
shims, so the panel owns no C-built elements; each shim reformats its value every
UTILITY_STATS_REFRESH_FRAMES frames and returns the cached text in between. The STATS tab binds
stats.* query shims to text that Utility_RefreshStats reformats from Stats_Compute at 5 Hz, and only
while that tab is shown.
*
**********************************************************************************************/
#include "system/ui/utility_panel_system.h"

#include <stdio.h>
#include <string.h>

#include "common/log.h"
#include "system/post_process.h"
#include "system/stats_system.h"
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/viewport_system.h"
#include "ui/ui_constructors.h"

// The telemetry text is reformatted once per this many frames, to avoid per-frame formatting churn.
#define UTILITY_STATS_REFRESH_FRAMES 20

static ViewHostSystem *utility_panel = NULL;

// Panel-owned backing buffers for the BIND_STRING results (the pointer must outlive the refresh
// call, exactly like the info strip's label buffers). An empty buffer means "not formatted yet".
static char utility_mem_text[32];
static char utility_fps_text[32];
static char utility_ftime_text[32];

// STYLE tab state: the preset chips (one per preset below), the preset each one applies, and the
// style whose chip colours were last applied (so roles are only re-applied on change).
#define UTILITY_STYLE_CHIP_COUNT 3
static UIElement *utility_style_chip[UTILITY_STYLE_CHIP_COUNT] = {NULL};
static const PostFxStyle utility_style_chip_style[UTILITY_STYLE_CHIP_COUNT] = {
    POSTFX_STYLE_NONE, POSTFX_STYLE_16BIT, POSTFX_STYLE_8BIT};
static int utility_shown_style = -1; // -1 = chip colours never applied yet

// STATS tab state. The aggregates are recomputed only while the tab is shown, at most every
// UTILITY_STATS_TAB_PERIOD seconds; the text buffers keep the last values in between.
#define UTILITY_STATS_TAB_PERIOD 0.2  // seconds (5 Hz)
typedef enum UtilityStatsField
{
    UTILITY_STATS_SCOPE,
    UTILITY_STATS_TOTAL,
    UTILITY_STATS_SLEEPING,
    UTILITY_STATS_STATIC,
    UTILITY_STATS_DYNAMIC,
    UTILITY_STATS_VERTICES,
    UTILITY_STATS_ENERGY,
    UTILITY_STATS_AVG_LINEAR,
    UTILITY_STATS_AVG_ANGULAR,
    UTILITY_STATS_MAX_SPEED,
    UTILITY_STATS_FIELD_COUNT
} UtilityStatsField;
static char utility_stats_text[UTILITY_STATS_FIELD_COUNT][32];
static UIElement *utility_stats_view = NULL; // The STATS view container (enabled only while shown)
static double utility_stats_last_time = -1.0; // last_time of the previous recompute (-1 = never)

// LOG tab state: one chip per log level, the level each chip toggles, and the on/off mask whose
// colours were last applied (so roles are only re-applied on change; -1 = never applied yet).
static UIElement *utility_log_chip[LOG_LEVEL_COUNT] = {NULL};
static const LogLevel utility_log_chip_level[LOG_LEVEL_COUNT] = {
    LOG_LEVEL_ERROR, LOG_LEVEL_WARN, LOG_LEVEL_INFO, LOG_LEVEL_PROFILE};
static int utility_shown_log_mask = -1;

// Keys carried by the postfx.* bindings.
typedef enum UtilityPostFxField
{
    UTILITY_POSTFX_PIXEL_SIZE,
    UTILITY_POSTFX_LEVELS,
    UTILITY_POSTFX_DITHER,
} UtilityPostFxField;

// True on frames where the telemetry text should be reformatted: every UTILITY_STATS_REFRESH_FRAMES
// frames, or whenever the buffer has never been filled (so a fresh panel never shows a blank value).
static bool Utility_ShouldRefresh(const char *buffer)
{
    return buffer[0] == '\0' || frame_counter.total_frames % UTILITY_STATS_REFRESH_FRAMES == 0;
}

// Memory in KiB currently allocated through the engine allocator ("%.1f").
static BindingValue Utility_QueryMem(int key)
{
    (void)key;
    if (Utility_ShouldRefresh(utility_mem_text))
    {
        snprintf(utility_mem_text, sizeof(utility_mem_text), "%.1f", (double)(GetCurrentMemoryAllocated() / 1024.0f));
    }
    return (BindingValue){ .type = BIND_STRING, .as.s = utility_mem_text };
}

// Frames per second ("%.1f").
static BindingValue Utility_QueryFps(int key)
{
    (void)key;
    if (Utility_ShouldRefresh(utility_fps_text))
    {
        snprintf(utility_fps_text, sizeof(utility_fps_text), "%.1f", (double)frame_counter.fps);
    }
    return (BindingValue){ .type = BIND_STRING, .as.s = utility_fps_text };
}

// Frame time in milliseconds ("%.2f").
static BindingValue Utility_QueryFtime(int key)
{
    (void)key;
    if (Utility_ShouldRefresh(utility_ftime_text))
    {
        snprintf(utility_ftime_text, sizeof(utility_ftime_text), "%.2f", (double)(frame_counter.delta_time * 1000));
    }
    return (BindingValue){ .type = BIND_STRING, .as.s = utility_ftime_text };
}

// Query for a post-process parameter (shown in the STYLE tab).
static BindingValue Utility_QueryPostFx(int key)
{
    PostFxParams params = PostFX_GetParams();
    float value = 0.0f;
    switch ((UtilityPostFxField)key)
    {
    case UTILITY_POSTFX_PIXEL_SIZE: value = params.pixel_size; break;
    case UTILITY_POSTFX_LEVELS: value = params.colour_levels; break;
    case UTILITY_POSTFX_DITHER: value = params.dither_strength; break;
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = value };
}

// Query for a STATS tab value: returns the text last formatted by Utility_RefreshStats.
static BindingValue Utility_QueryStats(int key)
{
    return (BindingValue){ .type = BIND_STRING, .as.s = utility_stats_text[key] };
}

// Recompute and format the STATS tab values, only while the tab is shown and the refresh period has
// elapsed. The scope follows the Entity Manager header: selected entities when any are selected (a
// lone stale ref counts as none, as there), else every entity in the context world.
static void Utility_RefreshStats(void)
{
    if (!UIElement_IsEnabled(utility_stats_view))
    {
        return;
    }
    double now = frame_counter.last_time;
    if (utility_stats_last_time >= 0.0 && now - utility_stats_last_time < UTILITY_STATS_TAB_PERIOD)
    {
        return;
    }
    utility_stats_last_time = now;

    StatsResult stats;
    bool selected = PanelShared_CountKind(TARGET_KIND_ENTITY) > 0;
    if (selected)
    {
        Stats_Compute(STATS_SCOPE_SELECTION, &stats);
        selected = stats.total > 0;
    }
    if (!selected)
    {
        Stats_Compute(STATS_SCOPE_CONTEXT_WORLD, &stats);
    }

    char (*t)[32] = utility_stats_text;
    snprintf(t[UTILITY_STATS_SCOPE], 32, "%s - %d", selected ? "SELECTED" : "ALL", stats.total);
    snprintf(t[UTILITY_STATS_TOTAL], 32, "%d", stats.total);
    snprintf(t[UTILITY_STATS_SLEEPING], 32, "%d", stats.sleeping);
    snprintf(t[UTILITY_STATS_STATIC], 32, "%d", stats.static_count);
    snprintf(t[UTILITY_STATS_DYNAMIC], 32, "%d", stats.dynamic_count);
    snprintf(t[UTILITY_STATS_VERTICES], 32, "%d", stats.vertices);
    snprintf(t[UTILITY_STATS_ENERGY], 32, "%.1f", (double)stats.kinetic_energy);
    snprintf(t[UTILITY_STATS_AVG_LINEAR], 32, "%.2f", (double)stats.avg_linear_speed);
    snprintf(t[UTILITY_STATS_AVG_ANGULAR], 32, "%.2f", (double)stats.avg_angular_speed);
    snprintf(t[UTILITY_STATS_MAX_SPEED], 32, "%.2f", (double)stats.max_speed);
}

// Commit path for the editable post-process fields. The setters clamp to a valid range and the
// field re-reads the clamped value through the query. Typing a value also enables the effect, so an
// edit is visible straight away.
static bool Utility_WritePostFx(int key, BindingValue value)
{
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    switch ((UtilityPostFxField)key)
    {
    case UTILITY_POSTFX_PIXEL_SIZE: PostFX_SetPixelSize(value.as.f); break;
    case UTILITY_POSTFX_LEVELS: PostFX_SetColourLevels(value.as.f); break;
    case UTILITY_POSTFX_DITHER: PostFX_SetDitherStrength(value.as.f); break;
    default: return false;
    }
    PostFX_SetEnabled(true);
    return true;
}

// Resolve the panel's binding names ("utility.*" telemetry and "postfx.*" style parameters) to the
// query shims above; anything else is unresolved.
static UIBinding Utility_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    static const struct { const char *name; BindingQueryFn query; } sources[] = {
        {"utility.mem", Utility_QueryMem},
        {"utility.fps", Utility_QueryFps},
        {"utility.ftime", Utility_QueryFtime},
    };
    if (binding_string)
    {
        for (size_t i = 0; i < ARRAY_COUNT(sources); i++)
        {
            if (!strcmp(binding_string, sources[i].name))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = sources[i].query,
                    .query_key = 0,
                    .value_type = BIND_STRING,
                };
            }
        }

        // Editable float parameters: one query + one write sink, told apart by the key.
        static const struct { const char *name; UtilityPostFxField key; } postfx_sources[] = {
            {"postfx.pixel_size", UTILITY_POSTFX_PIXEL_SIZE},
            {"postfx.levels", UTILITY_POSTFX_LEVELS},
            {"postfx.dither", UTILITY_POSTFX_DITHER},
        };
        for (size_t i = 0; i < ARRAY_COUNT(postfx_sources); i++)
        {
            if (!strcmp(binding_string, postfx_sources[i].name))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = Utility_QueryPostFx,
                    .query_key = (int)postfx_sources[i].key,
                    .value_type = BIND_FLOAT,
                    .write = Utility_WritePostFx,
                    .write_key = (int)postfx_sources[i].key,
                };
            }
        }

        // STATS tab values: one read-only string query, told apart by the key.
        static const char *stats_names[UTILITY_STATS_FIELD_COUNT] = {
            "stats.scope", "stats.total", "stats.sleeping", "stats.static", "stats.dynamic",
            "stats.vertices", "stats.energy", "stats.avg_lin", "stats.avg_ang", "stats.max",
        };
        for (int i = 0; i < UTILITY_STATS_FIELD_COUNT; i++)
        {
            if (!strcmp(binding_string, stats_names[i]))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = Utility_QueryStats,
                    .query_key = i,
                    .value_type = BIND_STRING,
                };
            }
        }
    }
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// The panel has no command buttons; every action name resolves to none.
static int Utility_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)cmd_string;
    (void)ctx;
    return 0;
}

// A preset chip was clicked: apply the preset it carries (OFF turns the pass off).
static void Utility_HandleStyleChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        PostFX_SetStyle(*(const PostFxStyle *)chip->interaction_user_data);
    }
}

// Acquire the STYLE tab's elements by id, wire the chip clicks and set the float display precision
// (the loader attaches bindings with precision 0, which would show 0.5 as a whole number).
static void Utility_RegisterStyleElements(UIElement *root)
{
    static const char *chip_ids[UTILITY_STYLE_CHIP_COUNT] = {"style_none", "style_16bit", "style_8bit"};
    for (int i = 0; i < UTILITY_STYLE_CHIP_COUNT; i++)
    {
        utility_style_chip[i] = PanelShared_Find(root, "UtilityPanel", chip_ids[i]);
        if (utility_style_chip[i])
        {
            utility_style_chip[i]->on_click = Utility_HandleStyleChipClick;
            utility_style_chip[i]->interaction_user_data = (void *)&utility_style_chip_style[i];
        }
    }

    static const char *field_ids[3] = {"style_pixel", "style_levels", "style_dither"};
    for (int i = 0; i < 3; i++)
    {
        UIElement *field = PanelShared_Find(root, "UtilityPanel", field_ids[i]);
        if (field && field->data.textbox.binding)
        {
            field->data.textbox.binding->precision = (i == 2) ? 2 : 1;
        }
    }
    utility_shown_style = -1; // Force the chip colours to be applied on the next draw.
}

// Highlight the chip for the active style (ACTIVE amber) and dim the rest (INACTIVE teal). Custom
// values highlight no chip. Only re-applied when the style changes.
static void Utility_RefreshStyleChips(void)
{
    int style = (int)PostFX_GetStyle();
    if (style == utility_shown_style || !utility_panel)
    {
        return;
    }
    utility_shown_style = style;
    for (int i = 0; i < UTILITY_STYLE_CHIP_COUNT; i++)
    {
        if (utility_style_chip[i])
        {
            UIElement_ApplyRoleColours(utility_style_chip[i], utility_panel->palette,
                                       (int)utility_style_chip_style[i] == style ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE);
        }
    }
}

// A log chip was clicked: flip the level it carries. The colours follow on the next refresh.
static void Utility_HandleLogChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        LogLevel level = *(const LogLevel *)chip->interaction_user_data;
        Log_SetLevelEnabled(level, !Log_IsLevelEnabled(level));
    }
}

// Acquire the LOG tab's chips by id and wire their clicks.
static void Utility_RegisterLogElements(UIElement *root)
{
    static const char *chip_ids[LOG_LEVEL_COUNT] = {"log_error", "log_warn", "log_info", "log_profile"};
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        utility_log_chip[i] = PanelShared_Find(root, "UtilityPanel", chip_ids[i]);
        if (utility_log_chip[i])
        {
            utility_log_chip[i]->on_click = Utility_HandleLogChipClick;
            utility_log_chip[i]->interaction_user_data = (void *)&utility_log_chip_level[i];
        }
    }
    utility_shown_log_mask = -1; // Force the chip colours to be applied on the next draw.
}

// Highlight the chip of every enabled level (ACTIVE amber) and dim the rest (INACTIVE teal). The levels
// can also change from RAYLIB_LOG or code, so the live state is compared each frame (a few bit tests).
static void Utility_RefreshLogChips(void)
{
    int mask = 0;
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        if (Log_IsLevelEnabled(utility_log_chip_level[i]))
        {
            mask |= 1 << i;
        }
    }
    if (mask == utility_shown_log_mask || !utility_panel)
    {
        return;
    }
    utility_shown_log_mask = mask;
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        if (utility_log_chip[i])
        {
            UIElement_ApplyRoleColours(utility_log_chip[i], utility_panel->palette,
                                       (mask & (1 << i)) ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE);
        }
    }
}

// Build the Utility panel: load utility_panel.xml and mount it on the utility viewport through
// the shared panel builder (no tab selector), then lay it out over the valid viewport space.
void InitUtilityPanel(void)
{
    const PanelMarkupDesc desc = {
        .file = UI_COMPONENTS_DIR "/utility_panel.xml",
        .viewport = &utility_panel_viewport,
        .host_padding = {5.0f, 5.0f},
        .resolve_binding = Utility_ResolveBinding,
        .resolve_command = Utility_ResolveCommand,
        .on_view_selected = ViewHostSystem_HandleViewSelected, // PERF | STYLE tab clicks
    };
    ViewSelector *selector = NULL;
    UIElement *root = NULL;
    utility_panel = PanelShared_BuildFromMarkup(&desc, &selector, &root);
    if (!utility_panel)
    {
        return;
    }
    Utility_RegisterStyleElements(root);
    Utility_RegisterLogElements(root);
    utility_stats_view = PanelShared_Find(root, "UtilityPanel", "stats_view");
    utility_stats_last_time = -1.0;
    UpdateUISpace(utility_panel->root, utility_panel->seed_box);
}

// Destroy the utility panel and clear its cached text.
void DestroyUtilityPanel(void)
{
    ViewHostSystem *panel = utility_panel;
    utility_panel = NULL;
    ViewHostSystem_Destroy(panel);

    utility_mem_text[0] = '\0';
    utility_fps_text[0] = '\0';
    utility_ftime_text[0] = '\0';
    for (int i = 0; i < UTILITY_STYLE_CHIP_COUNT; i++)
    {
        utility_style_chip[i] = NULL;
    }
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        utility_log_chip[i] = NULL;
    }
    utility_stats_view = NULL;
    for (int i = 0; i < UTILITY_STATS_FIELD_COUNT; i++)
    {
        utility_stats_text[i][0] = '\0';
    }
}

// Refresh the STYLE chips and (while shown) the STATS values, then draw the panel.
void DrawUtilityPanel(void)
{
    if (utility_panel)
    {
        Utility_RefreshStyleChips();
        Utility_RefreshLogChips();
        Utility_RefreshStats();
        ViewHostSystem_Draw(utility_panel);
    }
}

UIElement *GetUtilityPanelRoot(void)
{
    return utility_panel ? utility_panel->root : NULL;
}

ViewHostSystem *GetUtilityPanelViewHost(void)
{
    return utility_panel;
}
