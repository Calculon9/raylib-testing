/**********************************************************************************************
*
UTILITY PANEL SYSTEM MODULE (implementation)
*
Loads utility_panel.xml (PERF / STATS / LOG tabs; LOG holds one toggle chip per log level) and mounts it on the utility viewport through the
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
#include "system/stats_system.h"
#include "system/frame_profiler.h" // FrameProfiler_SetWanted (the STATS tab asks for the figures)
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/viewport_system.h"
#include "ui/ui_constructors.h"
#include <ctype.h>                     // tolower (a typed scene name)
#include "persistence/scene_io.h"
#include "system/scene_session.h"     // The save slots (SCENES tab)
#include "system/ui/dropdown.h"       // The SCENES tab's list of saves

// The telemetry text is reformatted once per this many frames, to avoid per-frame formatting churn.
#define UTILITY_STATS_REFRESH_FRAMES 20

static ViewHostSystem *utility_panel = NULL;

// Panel-owned backing buffers for the BIND_STRING results (the pointer must outlive the refresh
// call, exactly like the info strip's label buffers). An empty buffer means "not formatted yet".
static char utility_mem_text[32];
static char utility_fps_text[32];
static char utility_ftime_text[32];

// STATS tab state. The aggregates are recomputed only while the tab is shown, at most every
// UTILITY_STATS_TAB_PERIOD seconds; the text buffers keep the last values in between.
#define UTILITY_STATS_TAB_PERIOD 0.2  // seconds (5 Hz)
typedef enum UtilityStatsField
{
    UTILITY_STATS_SCOPE,
    UTILITY_STATS_TOTAL,
    UTILITY_STATS_BODIES_2D,
    UTILITY_STATS_BODIES_3D,
    UTILITY_STATS_SLEEPING,
    UTILITY_STATS_STATIC,
    UTILITY_STATS_DYNAMIC,
    UTILITY_STATS_AWAKE,
    UTILITY_STATS_PIECES,
    UTILITY_STATS_VERTICES,
    UTILITY_STATS_MAX_VERTICES,
    UTILITY_STATS_MATTER_BODIES,
    UTILITY_STATS_MATTER_CELLS,
    UTILITY_STATS_MATTER_BOX,
    UTILITY_STATS_MATTER_FACES,
    UTILITY_STATS_ENERGY,
    UTILITY_STATS_AVG_LINEAR,
    UTILITY_STATS_AVG_ANGULAR,
    UTILITY_STATS_MAX_SPEED,
    // The profiler's figures (frame_profiler.h): a phase reads "average / worst frame" in milliseconds, a counter its
    // average per frame.
    UTILITY_STATS_FRAME,
    UTILITY_STATS_UPDATE,
    UTILITY_STATS_DRAW,
    UTILITY_STATS_WAIT,
    UTILITY_STATS_PHYSICS_2D,
    UTILITY_STATS_PAIRS_TIME,
    UTILITY_STATS_SOLVE,
    UTILITY_STATS_PHYSICS_3D,
    UTILITY_STATS_MATTER_TIME,
    UTILITY_STATS_PAIRS_COUNT,
    UTILITY_STATS_CONTACTS_3D,
    UTILITY_STATS_WARM_3D,
    UTILITY_STATS_WORLDS,
    UTILITY_STATS_SHADOWS,
    UTILITY_STATS_LIGHTMAP,
    UTILITY_STATS_POSTFX,
    UTILITY_STATS_UI,
    UTILITY_STATS_GRID,
    UTILITY_STATS_CELLS,
    UTILITY_STATS_PAIRS_NEW,
    UTILITY_STATS_PAIRS_REUSED,
    UTILITY_STATS_SOLVES,
    UTILITY_STATS_3D_BROAD,
    UTILITY_STATS_3D_DETECT,
    UTILITY_STATS_3D_STATIC,
    UTILITY_STATS_3D_EVENTS,
    UTILITY_STATS_3D_PREPARE,
    UTILITY_STATS_3D_ITERATE,
    UTILITY_STATS_3D_SLEEP,
    UTILITY_STATS_FIELD_COUNT
} UtilityStatsField;
// Which profiler phase or counter each profiler field shows (a field with neither is not in these tables).
static const struct
{
    UtilityStatsField field;
    ProfilePhase phase;
} utility_phase_fields[] = {
    {UTILITY_STATS_FRAME, PROF_FRAME},         {UTILITY_STATS_UPDATE, PROF_UPDATE},
    {UTILITY_STATS_DRAW, PROF_DRAW},           {UTILITY_STATS_WAIT, PROF_ENDDRAW},
    {UTILITY_STATS_PHYSICS_2D, PROF_PHYSICS},  {UTILITY_STATS_PAIRS_TIME, PROF_PAIRS},
    {UTILITY_STATS_SOLVE, PROF_SOLVE},         {UTILITY_STATS_PHYSICS_3D, PROF_PHYSICS3D},
    {UTILITY_STATS_MATTER_TIME, PROF_MATTER},  {UTILITY_STATS_WORLDS, PROF_WORLDREGION},
    {UTILITY_STATS_SHADOWS, PROF_SHADOWS},     {UTILITY_STATS_LIGHTMAP, PROF_LIGHTMAP},
    {UTILITY_STATS_POSTFX, PROF_POSTFX},       {UTILITY_STATS_UI, PROF_UI},
    {UTILITY_STATS_3D_BROAD, PROF_3D_BROAD},   {UTILITY_STATS_3D_DETECT, PROF_3D_DETECT},
    {UTILITY_STATS_3D_STATIC, PROF_3D_STATIC},
    {UTILITY_STATS_3D_EVENTS, PROF_3D_EVENTS}, {UTILITY_STATS_3D_PREPARE, PROF_3D_PREPARE},
    {UTILITY_STATS_3D_ITERATE, PROF_3D_ITERATE}, {UTILITY_STATS_3D_SLEEP, PROF_3D_SLEEP},
};
static const struct
{
    UtilityStatsField field;
    ProfileCounter counter;
} utility_counter_fields[] = {
    {UTILITY_STATS_PAIRS_COUNT, PROFC_PAIRS_2D},
    {UTILITY_STATS_CONTACTS_3D, PROFC_CONTACTS_3D},
    {UTILITY_STATS_WARM_3D, PROFC_WARM_HITS_3D},
    {UTILITY_STATS_PAIRS_NEW, PROFC_PAIRS_DETECTED_3D},
    {UTILITY_STATS_PAIRS_REUSED, PROFC_PAIRS_REUSED_3D},
    {UTILITY_STATS_SOLVES, PROFC_CONTACT_SOLVES_3D},
};
static char utility_stats_text[UTILITY_STATS_FIELD_COUNT][32];
static UIElement *utility_stats_view = NULL; // The STATS view container (enabled only while shown)
static double utility_stats_last_time = -1.0; // last_time of the previous recompute (-1 = never)

// LOG tab state: one chip per log level, the level each chip toggles, and the on/off mask whose
// colours were last applied (so roles are only re-applied on change; -1 = never applied yet).
static UIElement *utility_log_chip[LOG_LEVEL_COUNT] = {NULL};
static const LogLevel utility_log_chip_level[LOG_LEVEL_COUNT] = {
    LOG_LEVEL_ERROR, LOG_LEVEL_WARN, LOG_LEVEL_INFO, LOG_LEVEL_PROFILE};
static int utility_shown_log_mask = -1;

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

// Query for a STATS tab value: returns the text last formatted by Utility_RefreshStats.
static BindingValue Utility_QueryStats(int key)
{
    return (BindingValue){ .type = BIND_STRING, .as.s = utility_stats_text[key] };
}

// Format the profiler's last published second into the STATS text: each phase as "average / worst frame" in
// milliseconds, each counter as its average per frame, and the cells as "present / all". "-" until the first second has
// been measured (the profiler starts when the tab opens).
static void Utility_FormatProfile(char (*t)[32])
{
    const FrameProfileSnapshot *snapshot = FrameProfiler_GetSnapshot();
    for (size_t i = 0; i < ARRAY_COUNT(utility_phase_fields); i++)
    {
        char *text = t[utility_phase_fields[i].field];
        const ProfilePhase phase = utility_phase_fields[i].phase;
        if (snapshot->valid)
            snprintf(text, 32, "%.2f / %.2f", snapshot->phase_avg_ms[phase], snapshot->phase_max_ms[phase]);
        else
            snprintf(text, 32, "-");
    }
    for (size_t i = 0; i < ARRAY_COUNT(utility_counter_fields); i++)
    {
        char *text = t[utility_counter_fields[i].field];
        if (snapshot->valid)
            snprintf(text, 32, "%.1f", snapshot->counter_avg[utility_counter_fields[i].counter]);
        else
            snprintf(text, 32, "-");
    }
    // The grid is drawn in two passes, so its time is their sum.
    if (snapshot->valid)
    {
        snprintf(t[UTILITY_STATS_GRID], 32, "%.2f / %.2f",
                 snapshot->phase_avg_ms[PROF_GRIDFILL] + snapshot->phase_avg_ms[PROF_GRIDLINES],
                 snapshot->phase_max_ms[PROF_GRIDFILL] + snapshot->phase_max_ms[PROF_GRIDLINES]);
        snprintf(t[UTILITY_STATS_CELLS], 32, "%ld / %ld", snapshot->cells_present, snapshot->cells);
    }
    else
    {
        snprintf(t[UTILITY_STATS_GRID], 32, "-");
        snprintf(t[UTILITY_STATS_CELLS], 32, "-");
    }
}
// Recompute and format the STATS tab values, only while the tab is shown and the refresh period has
// elapsed. The scope follows the Entity Manager header: selected entities when any are selected (a
// lone stale ref counts as none, as there), else every entity in the context world.
static void Utility_RefreshStats(void)
{
    // The profiler measures only while its figures are shown (or logged), so it costs nothing with the tab closed.
    FrameProfiler_SetWanted(UIElement_IsEnabled(utility_stats_view));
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
    snprintf(t[UTILITY_STATS_BODIES_2D], 32, "%d", stats.bodies_2d);
    snprintf(t[UTILITY_STATS_BODIES_3D], 32, "%d", stats.bodies_3d);
    snprintf(t[UTILITY_STATS_SLEEPING], 32, "%d", stats.sleeping);
    snprintf(t[UTILITY_STATS_STATIC], 32, "%d", stats.static_count);
    snprintf(t[UTILITY_STATS_DYNAMIC], 32, "%d", stats.dynamic_count);
    snprintf(t[UTILITY_STATS_AWAKE], 32, "%d", stats.awake);
    snprintf(t[UTILITY_STATS_PIECES], 32, "%d", stats.collider_pieces);
    snprintf(t[UTILITY_STATS_VERTICES], 32, "%d", stats.vertices);
    snprintf(t[UTILITY_STATS_MAX_VERTICES], 32, "%d", stats.max_vertices);
    snprintf(t[UTILITY_STATS_MATTER_BODIES], 32, "%d", stats.matter_bodies);
    snprintf(t[UTILITY_STATS_MATTER_CELLS], 32, "%d", stats.matter_cells);
    snprintf(t[UTILITY_STATS_MATTER_BOX], 32, "%d", stats.matter_box_cells);
    snprintf(t[UTILITY_STATS_MATTER_FACES], 32, "%d", stats.matter_faces);
    snprintf(t[UTILITY_STATS_ENERGY], 32, "%.1f", (double)stats.kinetic_energy);
    snprintf(t[UTILITY_STATS_AVG_LINEAR], 32, "%.2f", (double)stats.avg_linear_speed);
    snprintf(t[UTILITY_STATS_AVG_ANGULAR], 32, "%.2f", (double)stats.avg_angular_speed);
    snprintf(t[UTILITY_STATS_MAX_SPEED], 32, "%.2f", (double)stats.max_speed);
    Utility_FormatProfile(t);
}

// ----------------------------------------------------------------------------------------
// SCENES tab: the save slots (scene_io.h). The dropdown button shows the current slot; its list is the saves, newest
// first, read when it opens, and picking one asks to load it (ScenePrompt_Load). SAVE AS SCENE saves to the typed name.
// ----------------------------------------------------------------------------------------
static UIElement *scene_select_button = NULL;                      // The dropdown button (shows the current slot)
static char scene_shown_slot[SCENE_SLOT_NAME_MAX] = "";            // What it shows (rewritten when the slot changes)
static char scene_save_name[SCENE_SLOT_NAME_MAX];                  // The Name field's text
static char scene_slots[SCENE_MAX_SLOTS][SCENE_SLOT_NAME_MAX];     // The list as it was opened
static int scene_slot_count = 0;

// The text of save `index` in the open list.
static const char *Scenes_ListLabel(int index, void *user)
{
    (void)user;
    return (index >= 0 && index < scene_slot_count) ? scene_slots[index] : "";
}

// A save was picked from the list: ask to load it (the confirmation dialog, then the load at the service point).
static void Scenes_ListPick(int index, void *user)
{
    (void)user;
    if (index >= 0 && index < scene_slot_count)
    {
        ScenePrompt_Load(scene_slots[index]);
    }
}

// The dropdown button was clicked: list the saves (newest first), the current slot lit.
static void Scenes_HandleSelectClick(UIElement *button)
{
    scene_slot_count = SceneIO_ListSlots(scene_slots, SCENE_MAX_SLOTS);
    int current = -1;
    for (int i = 0; i < scene_slot_count; i++)
    {
        current = (strcmp(scene_slots[i], SceneIO_CurrentSlot()) == 0) ? i : current;
    }
    Dropdown_Open(&(DropdownDesc){.anchor = button, .host = utility_panel, .count = scene_slot_count,
                                  .label = Scenes_ListLabel, .selected = current, .on_pick = Scenes_ListPick});
}

// SAVE AS SCENE was clicked: save to the typed name (capitals made small, spaces made _; empty: the current slot). An
// unsafe name is refused by SceneIO_RequestSave, which reports it in the status text.
static void Scenes_HandleSaveClick(UIElement *button)
{
    (void)button;
    char name[SCENE_SLOT_NAME_MAX];
    size_t length = 0;
    for (const char *c = scene_save_name; *c && length + 1 < sizeof name; c++)
    {
        name[length++] = (*c == ' ') ? '_' : (char)tolower((unsigned char)*c);
    }
    name[length] = '\0';
    SceneIO_RequestSave(length > 0 ? name : SceneIO_CurrentSlot());
}

// Query for the Name field: the typed text.
static BindingValue Scenes_QueryName(int key)
{
    (void)key;
    return (BindingValue){.type = BIND_STRING, .as.s = scene_save_name};
}

// Commit the Name field: keep the typed text as it is (it is checked when saved).
static bool Scenes_WriteName(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_STRING || !value.as.s)
    {
        return false;
    }
    snprintf(scene_save_name, sizeof scene_save_name, "%s", value.as.s);
    return true;
}

// Acquire the SCENES tab's buttons and wire their clicks.
static void Scenes_RegisterElements(UIElement *root)
{
    scene_select_button = PanelShared_Find(root, "UtilityPanel", "scene_select");
    if (scene_select_button)
    {
        scene_select_button->on_click = Scenes_HandleSelectClick;
        Dropdown_MarkButton(scene_select_button);
    }
    UIElement *save = PanelShared_Find(root, "UtilityPanel", "scene_save");
    if (save)
    {
        save->on_click = Scenes_HandleSaveClick;
    }
    scene_shown_slot[0] = '\0'; // Its text is written on the next refresh
}

// Show the current slot on the dropdown button when it has changed (a save or load elsewhere moves it).
static void Scenes_RefreshButton(void)
{
    const char *slot = SceneIO_CurrentSlot();
    if (scene_select_button && strcmp(slot, scene_shown_slot) != 0)
    {
        PanelShared_SetButtonText(scene_select_button, slot);
        snprintf(scene_shown_slot, sizeof scene_shown_slot, "%s", slot);
    }
}
// Resolve the panel's binding names ("utility.*" telemetry, "stats.*" values, "scene.save_name") to the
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

        // The SCENES tab's Name field.
        if (!strcmp(binding_string, "scene.save_name"))
        {
            return (UIBinding){.kind = UI_BIND_SRC_QUERY, .query = Scenes_QueryName, .value_type = BIND_STRING,
                               .write = Scenes_WriteName};
        }
        // STATS tab values: one read-only string query, told apart by the key.
        static const char *stats_names[UTILITY_STATS_FIELD_COUNT] = {
            "stats.scope", "stats.total", "stats.bodies_2d", "stats.bodies_3d", "stats.sleeping", "stats.static",
            "stats.dynamic", "stats.awake", "stats.pieces", "stats.vertices", "stats.max_vertices",
            "stats.matter_bodies", "stats.matter_cells", "stats.matter_box", "stats.matter_faces",
            "stats.energy", "stats.avg_lin", "stats.avg_ang", "stats.max",
            "stats.frame", "stats.update", "stats.draw", "stats.wait", "stats.physics_2d", "stats.pairs_time",
            "stats.solve", "stats.physics_3d", "stats.matter_time", "stats.pairs", "stats.contacts_3d",
            "stats.warm_3d", "stats.worlds", "stats.shadows", "stats.lightmap", "stats.postfx", "stats.ui",
            "stats.grid", "stats.cells", "stats.pairs_new", "stats.pairs_reused", "stats.solves", "stats.3d_broad", "stats.3d_detect", "stats.3d_static", "stats.3d_events", "stats.3d_prepare",
            "stats.3d_iterate", "stats.3d_sleep",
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
        .on_view_selected = ViewHostSystem_HandleViewSelected, // PERF | STATS | LOG | SCENES tab clicks
    };
    ViewSelector *selector = NULL;
    UIElement *root = NULL;
    utility_panel = PanelShared_BuildFromMarkup(&desc, &selector, &root);
    if (!utility_panel)
    {
        return;
    }
    Utility_RegisterLogElements(root);
    Scenes_RegisterElements(root);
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
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        utility_log_chip[i] = NULL;
    }
    utility_stats_view = NULL;
    scene_select_button = NULL;
    for (int i = 0; i < UTILITY_STATS_FIELD_COUNT; i++)
    {
        utility_stats_text[i][0] = '\0';
    }
}

// Refresh the LOG chips and (while shown) the STATS values, then draw the panel.
void DrawUtilityPanel(void)
{
    if (utility_panel)
    {
        Utility_RefreshLogChips();
        Utility_RefreshStats();
        Scenes_RefreshButton();
        ViewHostSystem_Draw(utility_panel);
    }
}

UIElement *GetUtilityPanelRoot(void)
{
    return utility_panel ? utility_panel->root : NULL;
}
