/**********************************************************************************************
*
TOOLBAR SYSTEM MODULE (implementation)
*
Loads toolbar.xml, mounts it as a single-view ViewHostSystem against the far-left toolbar
viewport band, and wires each tool button as a radio-exclusive toggle. A button's binding= is a
live query source reporting whether that tool is the active one (BIND_INT 0/1), and its action= resolves through the command system to a tool
command that sets the active tool radio-exclusively.

The Nudge tool action itself (Toolbar_ApplyNudgeToEntity) is applied additively at the world
click-confirmed site in universe_system.c; it never suppresses the normal selection/drag/marquee
input.
*
**********************************************************************************************/
#include "system/ui/toolbar_system.h"

#include <string.h>
#include <math.h> // cosf / sinf

#include "system/ui/ui_icons.h"          // UIIcon_Draw* glyphs (relocated Nudge + nine toggles)
#include "system/ui/ui_loader.h"
#include "system/ui/panel_shared.h"      // PanelShared_Find (logs a missing markup id)
#include "system/view_host_system.h"
#include "system/viewport_system.h"
#include "system/ui_system.h"
#include "system/command_system.h"      // CommandSystem_ResolveString (shared command resolver)
#include "system/debug_overlay_system.h" // DebugOverlayId / IsDebugEnabled (toggle display source)
#include "common/common.h"               // PI, ZERO_VECTOR_2D, LOG_ERROR
#include "ui/ui.h"
#include "ui/binding.h"
#include "entities/entity_registry.h"    // EntityRegistry_GetEntity / EntityRegistry_IsIdActive
#include "entities/entity_flags.h"       // ENTITY_CONSTRAINT_PINNED
#include "physics/body2d.h"           // Body2d / Body2d_Wake
#include "math/helpers.h"                // GetRandomFloat
#include "physics/body3d.h"              // Body3d / Body3d_Wake (nudging a 3D body)
#include "system/world_system.h" // WorldGridMode, world_grid_mode (the grid display setting)
#include "world/world3d.h"               // World3d_GetBody
#include "world/matter_body3d.h"           // MATTER_NUDGE_GRACE
#include "system/entities/matter_system.h" // MatterSystem_Exempt (a nudged body is not damaged)
#include "system/graphics_settings.h"    // GraphicsSettings_Get (the Nudge strength)
#include "system/ui/tool_options.h"      // ToolOptions_Open (the tool buttons' right-click)
#include "entities/entity_catalogue.h"   // Catalogue_GetId (spawn hint prefab name)
#include "world/world.h"                 // TilePalette_NameForType (paint hint tile name)
#include "editor/transform_gizmo.h"      // The transform tool's mode (its button's state and hint)
#include "editor/undo.h"                 // Undo_NoteEdit (a nudge is an undo step)
#include "system/player_system.h"        // PlayerSystem_IsActive (the play button's state)
#include "world/collider_view.h"         // The collider view's mode (the hull button's hint)

// ============================================================================
// Panel + tool tuning (module-owned)
// ============================================================================
static ViewHostSystem *toolbar = NULL;

// ============================================================================
// Nudge tool action (public: called from the world click-confirmed commit site)
// ============================================================================

// Nudge a 3D body: add the nudge speed in a random direction on the upper half of a sphere (world-local, z up), so it
// can hop as well as slide; a downward push would only drive it into what it rests on. Picking the z part evenly in
// 0 .. 1 and the heading evenly round gives directions spread evenly over the half sphere (Archimedes' hat-box
// theorem: equal heights of a sphere have equal areas). Skips bodies held still (static or pinned bodies have no
// inverse mass) and returns whether it nudged one.
static bool NudgeBody3d(EntityId id, float strength)
{
    World3d *world = NULL;
    Body3d *body = World3d_GetBody(id, &world);
    if (!body || body->inv_mass <= 0.0f)
    {
        return false;
    }
    Undo_NoteEdit(); // A nudge is undoable (the click's press snapshot)
    MatterSystem_Exempt(&world->base, id, MATTER_NUDGE_GRACE); // The hop it causes must not break a matter body
    Body3d_Wake(body); // A sleeping body would otherwise ignore the change
    const float angle = GetRandomFloat(0.0f, 2.0f * PI);
    const float up = GetRandomFloat(0.0f, 1.0f);           // The direction's z part
    const float across = sqrtf(fmaxf(0.0f, 1.0f - (up * up))); // Its horizontal part, so the direction is unit length
    body->linear_velocity.x += cosf(angle) * across * strength;
    body->linear_velocity.y += sinf(angle) * across * strength;
    body->linear_velocity.z += up * strength;
    return true;
}

// Apply one random-direction linear impulse to the entity, additively. Wakes a sleeping body
// first (a sleeping body ignores small velocity changes), skips position-locked bodies (their
// velocity/momentum are zeroed each physics step anyway), and keeps momentum consistent with the
// new velocity for any same-frame reader (Body2d_Integrate recomputes momentum = mass * velocity next
// step regardless). Linear only, no torque.
void Toolbar_ApplyNudgeToEntity(EntityId id)
{
    // Re-validate the id before resolving: the click-resolved ref was captured at press time, so
    // the entity could have been removed between press and this commit.
    if (!EntityRegistry_IsIdActive(id))
    {
        return;
    }

    // The strength is the Nudge tool's setting (right-click its button), the same speed change in 2D and 3D.
    const float strength = GraphicsSettings_Get()->tools[GRAPHICS_TOOL_NUDGE_STRENGTH];
    Body2d *obj = EntityRegistry_GetEntity(id);
    if (!obj)
    {
        NudgeBody3d(id, strength); // Not a 2D object: a 3D body, or nothing
        return;
    }

    // A position-locked body cannot be nudged: its velocity/momentum are wiped each step.
    if (obj->constraints & (ENTITY_CONSTRAINT_PINNED | ENTITY_CONSTRAINT_STATIC))
    {
        return;
    }

    Undo_NoteEdit(); // A nudge is undoable (the click's press snapshot)

    // Wake first so the impulse is not swallowed by the sleep threshold.
    Body2d_Wake(obj);

    // Random unit direction scaled by the Nudge strength, added on top of current velocity.
    float angle = GetRandomFloat(0.0f, 2.0f * PI);
    obj->velocity.x += cosf(angle) * strength;
    obj->velocity.y += sinf(angle) * strength;

    // Keep momentum in step with the new velocity (mirrors Body2d_Integrate' momentum = mass * velocity
    // and the drag path's same-frame consistency).
    obj->momentum.x = obj->mass * obj->velocity.x;
    obj->momentum.y = obj->mass * obj->velocity.y;
}

// ============================================================================
// Binding query shim (returns BIND_INT 0/1)
// ============================================================================

// Report whether the keyed tool is the active one, as a canonical 0/1 BIND_INT so the toggle
// button shows pressed/unpressed. The key carries the ActiveTool value.
static BindingValue Toolbar_QueryToolActive(int tool_key)
{
    return (BindingValue){ .type = BIND_INT,
                           .as.i = UIState_IsToolActive((ActiveTool)tool_key) ? 1 : 0 };
}

// Report whether the independent geometry editor is on, as a canonical 0/1 BIND_INT. The key is
// unused (the flag is a single global) but the signature must match BindingQueryFn.
static BindingValue Toolbar_QueryGeometryEdit(int unused_key)
{
    (void)unused_key;
    return (BindingValue){ .type = BIND_INT, .as.i = UIState_IsGeometryEditActive() ? 1 : 0 };
}

// Constant-off query for the momentary file buttons (Save / Load). They are never "on", but a binding is what
// gives a button the INACTIVE role fill and the glyph ink, so they bind to this instead of an invented colour.
static BindingValue Toolbar_QueryAlwaysOff(int unused_key)
{
    (void)unused_key;
    return (BindingValue){ .type = BIND_INT, .as.i = 0 };
}

// ============================================================================
// Debug-toggle display machinery (debug overlay toggles)
// ============================================================================

// Map a toggle binding suffix to its DebugOverlayId. The three authored namespaces name each
// toggle's true category and state owner (gizmo.* object overlays, view.* view/display settings,
// debug.* developer diagnostics); all resolve through the DebugOverlayId facade + IsDebugEnabled,
// so this mapping is purely about honest naming, not wiring. Returns false (leaving *out
// untouched) for an unrecognised suffix so the caller can report the binding as unresolved.
static bool Toolbar_ResolveOverlayName(const char *suffix, DebugOverlayId *out)
{
    if (!suffix || !out)
        return false;

    // debug.* (diagnostics)
    if (!strcmp(suffix, "dashboard"))                 { *out = DEBUG_DASHBOARD;            return true; }
    // view.* (view/display settings)
    if (!strcmp(suffix, "viewport-grid"))             { *out = DEBUG_VIEWPORT_GRID;        return true; }
    if (!strcmp(suffix, "world-grid"))                { *out = DEBUG_WORLD_GRID;           return true; }
    if (!strcmp(suffix, "world-grid-labels"))         { *out = DEBUG_WORLD_GRID_LABELS;    return true; }
    if (!strcmp(suffix, "universe-grid-labels"))      { *out = DEBUG_UNIVERSE_GRID_LABELS; return true; }
    if (!strcmp(suffix, "ui-borders"))                { *out = DEBUG_UI_BORDERS;           return true; }
    // gizmo.* (object inspection overlays)
    if (!strcmp(suffix, "object-axes"))               { *out = DEBUG_ENTITY_AXES;          return true; }
    if (!strcmp(suffix, "object-hull"))               { *out = DEBUG_ENTITY_HULL;          return true; }
    if (!strcmp(suffix, "object-aabb"))               { *out = DEBUG_ENTITY_AABB;          return true; }
    if (!strcmp(suffix, "object-cells"))              { *out = DEBUG_ENTITY_CELLS;         return true; }
    if (!strcmp(suffix, "collisions"))                { *out = DEBUG_COLLISIONS;           return true; }
    if (!strcmp(suffix, "object-names"))              { *out = DEBUG_ENTITY_NAMES;         return true; }

    return false; // Unrecognised overlay name
}

// Query shim matching BindingQueryFn (BindingValue(int)): report whether the keyed debug overlay
// is enabled, normalised to a canonical 0/1 BIND_INT so the bound toggle renders pressed/unpressed
// (and its base-name text + amber-on/dim-off fill). The key carries the DebugOverlayId.
static BindingValue Toolbar_QueryDebugEnabled(int overlay_key)
{
    return (BindingValue){ .type = BIND_INT,
                           .as.i = IsDebugEnabled((DebugOverlayId)overlay_key) ? 1 : 0 };
}

// ============================================================================
// Wheel-cycle handlers (on_scroll hooks for the consolidated tool buttons)
// ============================================================================

// Cycle the active paint tile type by the wheel direction while the cell-paint button is
// hovered. Forward (delta>0) advances via the existing UIState_CycleActiveTileType; backward
// (delta<0) steps to active-1 via UIState_SetActiveTileType, which wraps negatives correctly.
// Selection is independent of the active tool (preserving today's cycle semantics), so there is
// no tool-active gate. The outer wheel gate in ProcessUIInput means a zero delta never reaches here.
static void Toolbar_ScrollCycleTileType(UIElement *e, float delta)
{
    (void)e;
    if (delta > 0.0f)
    {
        UIState_CycleActiveTileType();
    }
    else if (delta < 0.0f)
    {
        UIState_SetActiveTileType(UIState_GetActiveTileType() - 1);
    }
}

// Spawn-prefab counterpart of Toolbar_ScrollCycleTileType, same shape over the prefab API: the
// wheel cycles the active spawn prefab while the spawn button is hovered, independent of the
// active tool. Backward steps rely on UIState_SetActivePrefab wrapping negatives correctly.
static void Toolbar_ScrollCyclePrefab(UIElement *e, float delta)
{
    (void)e;
    if (delta > 0.0f)
    {
        UIState_CycleActivePrefab();
    }
    else if (delta < 0.0f)
    {
        UIState_SetActivePrefab(UIState_GetActivePrefab() - 1);
    }
}

// ============================================================================
// Hover-hint callbacks (on_hint hooks for the detail strip)
// ============================================================================
// Each button's STATIC description comes from its hint= attribute in toolbar.xml; these hooks
// only append the LIVE values (current state / active selection), so the markup stays the single
// home for wording and the strings below never repeat it.

// Append " ON"/" OFF" style state for a flag, as one segment.
static void Toolbar_AppendState(char *out, size_t cap, bool on)
{
    UIHint_AppendSegment(out, cap, "%s", on ? "ON" : "OFF");
}

// Nudge tool hint: its strength and whether the tool is currently active.
static void Toolbar_HintNudge(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    UIHint_AppendSegment(out, cap, "Strength: %.1f u/s", GraphicsSettings_Get()->tools[GRAPHICS_TOOL_NUDGE_STRENGTH]);
    Toolbar_AppendState(out, cap, UIState_IsToolActive(TOOL_NUDGE));
}

// Nudge button right-click: open the tool options card beside it (the Nudge strength).
static void Toolbar_NudgeRightClick(UIElement *button)
{
    ToolOptions_Open(button, TOOL_OPTIONS_NUDGE);
}

// Blast tool hint: its radius and speed, and whether the tool is currently active.
static void Toolbar_HintBlast(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    const float *tools = GraphicsSettings_Get()->tools;
    UIHint_AppendSegment(out, cap, "%.2f u, %.1f u/s", tools[GRAPHICS_TOOL_BLAST_RADIUS],
                         tools[GRAPHICS_TOOL_BLAST_SPEED]);
    Toolbar_AppendState(out, cap, UIState_IsToolActive(TOOL_BLAST));
}

// Blast button right-click: open the tool options card beside it (the Blast radius and speed).
static void Toolbar_BlastRightClick(UIElement *button)
{
    ToolOptions_Open(button, TOOL_OPTIONS_BLAST);
}
// Matter paint tool hint: the brush's radius and depth in cells, and whether the tool is active.
static void Toolbar_HintMatterPaint(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    const float *tools = GraphicsSettings_Get()->tools;
    UIHint_AppendSegment(out, cap, "r %.1f, depth %.1f cells", tools[GRAPHICS_TOOL_PAINT_RADIUS],
                         tools[GRAPHICS_TOOL_PAINT_DEPTH]);
    Toolbar_AppendState(out, cap, UIState_IsToolActive(TOOL_MATTER_PAINT));
}
// Matter paint button right-click: open the tool options card beside it (the brush radius and depth).
static void Toolbar_MatterPaintRightClick(UIElement *button)
{
    ToolOptions_Open(button, TOOL_OPTIONS_MATTER_PAINT);
}

// Cell paint tool hint: report the active tile and whether the tool is active.
static void Toolbar_HintCellPaint(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    int type = UIState_GetActiveTileType();
    UIHint_AppendSegment(out, cap, "Tile: %s (%d)", TilePalette_NameForType(type), type);
    Toolbar_AppendState(out, cap, UIState_IsToolActive(TOOL_CELL_PAINT));
}

// Spawn tool hint: report the active prefab and whether the tool is active.
static void Toolbar_HintSpawn(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    const char *prefab_id = Catalogue_GetId(UIState_GetActivePrefab()); // "" when empty.
    UIHint_AppendSegment(out, cap, "Prefab: %s", (prefab_id && *prefab_id) ? prefab_id : "none");
    Toolbar_AppendState(out, cap, UIState_IsToolActive(TOOL_SPAWN));
}

// Play button hint: the view the next Play starts in (the wheel over the button cycles it).
static void Toolbar_HintPlay(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    static const char *const names[PLAYER_VIEW_COUNT] = {"First person", "Third person"};
    UIHint_AppendSegment(out, cap, "View: %s (wheel to change), %.1f u/s", names[PlayerSystem_GetView()],
                         GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_WALK_SPEED]);
}
// Play button right-click: open the tool options card beside it (the play profile).
static void Toolbar_PlayRightClick(UIElement *button)
{
    ToolOptions_Open(button, TOOL_OPTIONS_PLAY);
}
// Wheel over the play button: cycle the view the next Play starts in, as the wheel over the spawn button cycles prefabs.
static void Toolbar_ScrollCyclePlayView(UIElement *e, float delta)
{
    (void)e;
    if (delta != 0.0f)
    {
        PlayerSystem_CycleView(delta > 0.0f ? 1 : -1);
    }
}
// Transform button right-click: open the tool options card beside it (snap steps and the group's pivot).
static void Toolbar_TransformRightClick(UIElement *button)
{
    ToolOptions_Open(button, TOOL_OPTIONS_TRANSFORM);
}
// Transform tool hint: its current mode.
static void Toolbar_HintTransform(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    // One name per mode, in TransformGizmoMode order (sized by the count, so a new mode cannot read past the end).
    static const char *const names[TRANSFORM_GIZMO_MODE_COUNT] = {"OFF", "MOVE", "ROTATE", "SCALE"};
    UIHint_AppendSegment(out, cap, "Mode: %s (click to step)", names[TransformGizmo_GetMode()]);
}

// Report whether the transform tool is on (MOVE, ROTATE or SCALE), as a canonical 0/1 BIND_INT.
static BindingValue Toolbar_QueryTransform(int unused_key)
{
    (void)unused_key;
    return (BindingValue){.type = BIND_INT, .as.i = TransformGizmo_GetMode() != TRANSFORM_GIZMO_OFF ? 1 : 0};
}

// Report whether play mode is on, as a canonical 0/1 BIND_INT.
static BindingValue Toolbar_QueryPlay(int unused_key)
{
    (void)unused_key;
    return (BindingValue){.type = BIND_INT, .as.i = PlayerSystem_IsActive() ? 1 : 0};
}

// Collider view hint: its current mode (the button steps LOOK -> BOTH -> COLLIDER; world/collider_view.h).
static void Toolbar_HintColliderView(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    UIHint_AppendSegment(out, cap, "View: %s (click to step)", ColliderView_ModeName(ColliderView_GetMode()));
}

// Geometry-edit toggle hint: report whether vertex editing is enabled.
static void Toolbar_HintGeometryEdit(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    Toolbar_AppendState(out, cap, UIState_IsGeometryEditActive());
}

// Maps each debug-overlay toggle's element id to the overlay whose state it reports.
typedef struct ToolbarToggleHint
{
    const char *element_id;
    DebugOverlayId overlay;
} ToolbarToggleHint;

static const ToolbarToggleHint toolbar_toggle_hints[] = {
    { "toggle_dashboard",            DEBUG_DASHBOARD },
    { "toggle_viewport_grid",        DEBUG_VIEWPORT_GRID },
    { "toggle_world_grid_labels",    DEBUG_WORLD_GRID_LABELS },
    { "toggle_universe_grid_labels", DEBUG_UNIVERSE_GRID_LABELS },
    { "toggle_ui_borders",           DEBUG_UI_BORDERS },
    { "toggle_entity_axes",          DEBUG_ENTITY_AXES },
    { "toggle_entity_aabb",          DEBUG_ENTITY_AABB },
    { "toggle_entity_cells",         DEBUG_ENTITY_CELLS },
    { "toggle_collisions",           DEBUG_COLLISIONS },
    { "toggle_entity_names",         DEBUG_ENTITY_NAMES },
};

// World grid hint: the toggle cycles three display modes, so name the current one instead of a
// plain ON/OFF. (This button is deliberately absent from toolbar_toggle_hints below.)
static void Toolbar_HintWorldGrid(const UIElement *e, char *out, size_t cap)
{
    (void)e;
    const char *mode_label = "Off";
    switch (world_grid_mode)
    {
        case WORLD_GRID_MODE_FULL:   mode_label = "Grid + border"; break;
        case WORLD_GRID_MODE_BORDER: mode_label = "Border only";   break;
        default:                     break; // WORLD_GRID_MODE_OFF
    }
    UIHint_AppendSegment(out, cap, "%s", mode_label);
}

// Debug-overlay toggle hint: look the hovered button up by its id and report that overlay's
// state. Runs only for the one hovered element, so the linear scan over nine entries is free.
static void Toolbar_HintOverlayToggle(const UIElement *e, char *out, size_t cap)
{
    for (size_t i = 0; i < sizeof(toolbar_toggle_hints) / sizeof(toolbar_toggle_hints[0]); i++)
    {
        if (!strcmp(e->id, toolbar_toggle_hints[i].element_id))
        {
            Toolbar_AppendState(out, cap, IsDebugEnabled(toolbar_toggle_hints[i].overlay));
            return;
        }
    }
}

// ============================================================================
// UI loader resolvers (application-specific)
// ============================================================================

// Authored binding names of the radio-exclusive tools, each mapped to its ActiveTool value.
static const struct { const char *name; ActiveTool tool; } toolbar_tool_bindings[] = {
    { "tool.nudge",      TOOL_NUDGE },
    { "tool.cell-paint", TOOL_CELL_PAINT },
    { "tool.spawn",      TOOL_SPAWN },
    { "tool.blast",      TOOL_BLAST },
    { "tool.matter-paint", TOOL_MATTER_PAINT },
};

// Resolve a toolbar button's binding= name to a live query source. The tool.* names map to the
// tool's active-state query (radio-exclusive) and "tool.geometry-edit" to the independent geometry
// editor flag, so every toolbar button takes the shared toggle fill. The gizmo.* / view.* / debug.* toggle
// namespaces strip their prefix, resolve the suffix to a
// DebugOverlayId and return a query over Toolbar_QueryDebugEnabled; an unknown overlay name is
// unresolved. Anything else is unresolved.
static UIBinding Toolbar_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;

    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }

    // Tools: radio-exclusive active-state sources.
    for (size_t i = 0; i < sizeof(toolbar_tool_bindings) / sizeof(toolbar_tool_bindings[0]); i++)
    {
        if (!strcmp(binding_string, toolbar_tool_bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Toolbar_QueryToolActive,
                .query_key = (int)toolbar_tool_bindings[i].tool,
                .value_type = BIND_INT,
            };
        }
    }

    // Transform tool: lit while it is in MOVE or ROTATE.
    if (!strcmp(binding_string, "tool.transform"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Toolbar_QueryTransform,
            .query_key = 0,
            .value_type = BIND_INT,
        };
    }
    // Play mode: lit while it is on.
    if (!strcmp(binding_string, "tool.play"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Toolbar_QueryPlay,
            .query_key = 0,
            .value_type = BIND_INT,
        };
    }
    // Geometry editor: independent flag (not part of the radio tool set).
    if (!strcmp(binding_string, "tool.geometry-edit"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Toolbar_QueryGeometryEdit,
            .query_key = 0,
            .value_type = BIND_INT,
        };
    }

    // File buttons: momentary, never on (see Toolbar_QueryAlwaysOff).
    if (!strcmp(binding_string, "file.save") || !strcmp(binding_string, "file.load"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Toolbar_QueryAlwaysOff,
            .query_key = 0,
            .value_type = BIND_INT,
        };
    }

    // Debug-toggle namespaces: the prefix names the toggle's true category, the suffix is the
    // overlay name. Each resolves to a live query over IsDebugEnabled (via the overlay facade).
    const char *suffix = NULL;
    if      (!strncmp(binding_string, "gizmo.", 6)) suffix = binding_string + 6;
    else if (!strncmp(binding_string, "view.", 5))  suffix = binding_string + 5;
    else if (!strncmp(binding_string, "debug.", 6)) suffix = binding_string + 6;

    if (suffix)
    {
        DebugOverlayId id;
        if (Toolbar_ResolveOverlayName(suffix, &id))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Toolbar_QueryDebugEnabled,
                .query_key = (int)id,
                .value_type = BIND_INT,
            };
        }
        // Unknown overlay name -> unresolved (loader warns).
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }

    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// Resolve a toolbar button's action= string to a command code (shared command resolver). The
// toolbar's "tool-nudge" action maps to CMD_TOOL_NUDGE, which ExecuteCommand dispatches to the
// radio-exclusive active-tool toggle.
static int Toolbar_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)ctx;
    return CommandSystem_ResolveString(cmd_string);
}

// ============================================================================
// Lifecycle
// ============================================================================

// Build the toolbar from toolbar.xml and mount it as a single-view strip against the far-left
// toolbar viewport band.
void InitToolbar(void)
{
    if (toolbar)
    {
        return;
    }

    // 1) Load the authoritative markup with the toolbar's own resolvers (no view-type resolver:
    //    the toolbar is a single Container root, not a multi-view ViewHost).
    UIElement *root = UILoader_LoadFromFileWithResolvers(
        UI_COMPONENTS_DIR "/toolbar.xml",
        UIPalette_GetActive(),
        Toolbar_ResolveBinding,
        Toolbar_ResolveCommand,
        NULL,
        NULL);

    if (!root)
    {
        // XML is the single authoritative source; a load failure is an asset/build error.
        LOG_ERROR("InitToolbar: failed to load toolbar.xml; tool toolbar will not render");
        return;
    }

    // 2) Build the host against the dedicated far-left toolbar viewport band (carved by
    //    InitViewportLayout), build its real root, and re-parent the XML container under it
    //    (NEVER toolbar->root = root - that is the dangling-root bug).
    toolbar = ViewHostSystem_Create(&toolbar_viewport, 1.0f, ZERO_VECTOR_2D,
                                    UIPalette_GetActive(), ui_standard_stack_spacing);
    if (!toolbar)
    {
        DisposeUIElement(root);
        return;
    }

    ViewHostSystem_InitRoot(toolbar);      // Real UI_ELEMENT_ROOT + space + seed_box.
    AddElementToTree(root, toolbar->root);  // Re-parent XML container under the real root.

    // 2b) Attach the procedural glyphs to their buttons by id (the glyphs now live in ui_icons.c).
    //     Each button's label text is empty in the markup, so the renderer draws the on_draw glyph
    //     on top of the flat box. Every binding=/action= wiring is untouched; only the on_draw hook
    //     is added, one guarded line per button exactly as the Nudge button is wired.
    UIElement *b; // A button looked up for its glyph alone (no further wiring)
    UIElement *nudge_btn = PanelShared_Find(root, "Toolbar", "tool_nudge");
    if (nudge_btn)
    {
        nudge_btn->on_draw = UIIcon_DrawNudge;
        nudge_btn->on_right_click = Toolbar_NudgeRightClick; // Right-click sets the strength
    }

    // Cell paint tool glyph, wired exactly like the Nudge button. Its binding= supplies the shared
    // toggle fill and ink that the glyph draws with. The on_scroll
    // hook consolidates the retired tile-type cycle button onto this one: CLICK toggles the tool
    // (unchanged action="tool-cell-paint" -> CMD_TOOL_CELL_PAINT), WHEEL cycles the active tile
    // type. Click and wheel are independent base fields, so neither disturbs the other.
    UIElement *cell_paint_btn = PanelShared_Find(root, "Toolbar", "tool_cell_paint");
    if (cell_paint_btn)
    {
        cell_paint_btn->on_draw = UIIcon_DrawCellPaint;
        cell_paint_btn->on_scroll = Toolbar_ScrollCycleTileType; // wheel cycles tile type
    }

    // Spawn TOOL button: its binding= supplies the shared toggle fill and ink that the glyph draws
    // with. action="tool-spawn" resolves to CMD_TOOL_SPAWN on click. The
    // on_scroll hook consolidates the retired prefab cycle button onto this one: WHEEL cycles the
    // active spawn prefab (independent of the click toggle).
    UIElement *spawn_btn = PanelShared_Find(root, "Toolbar", "tool_spawn");
    if (spawn_btn)
    {
        spawn_btn->on_draw = UIIcon_DrawToolSpawn;
        spawn_btn->on_scroll = Toolbar_ScrollCyclePrefab;        // wheel cycles prefab
    }
    if ((b = PanelShared_Find(root, "Toolbar", "tool_blast")))
    {
        b->on_draw = UIIcon_DrawBlast;             // Blast tool glyph
        b->on_right_click = Toolbar_BlastRightClick; // Right-click sets the radius and speed
        b->on_hint = Toolbar_HintBlast;
    }
    if ((b = PanelShared_Find(root, "Toolbar", "tool_matter_paint")))
    {
        b->on_draw = UIIcon_DrawMatterPaint;              // Brush over cells glyph
        b->on_right_click = Toolbar_MatterPaintRightClick; // Right-click sets the brush radius and depth
        b->on_hint = Toolbar_HintMatterPaint;
    }

    // Toggle glyphs: look each up by id and attach its on_draw. Each button's binding= makes the
    // per-frame refresh set its fill (ACTIVE role fill or the flat input fill) and glyph ink.
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_dashboard")))            b->on_draw = UIIcon_DrawDashboard;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_viewport_grid")))        b->on_draw = UIIcon_DrawViewportGrid;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_world_grid")))           b->on_draw = UIIcon_DrawWorldGrid;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_world_grid_labels")))    b->on_draw = UIIcon_DrawWorldGridLabels;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_universe_grid_labels"))) b->on_draw = UIIcon_DrawUniverseGridLabels;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_ui_borders")))           b->on_draw = UIIcon_DrawUIBorders;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_axes")))          b->on_draw = UIIcon_DrawBodyAxes;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_hull")))          b->on_draw = UIIcon_DrawBodyHull;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_aabb")))          b->on_draw = UIIcon_DrawBodyAABB;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_cells")))         b->on_draw = UIIcon_DrawBodyCells;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_collisions")))           b->on_draw = UIIcon_DrawCollisions;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_names")))         b->on_draw = UIIcon_DrawNames;

    // Independent geometry-edit toggle: bound to the geometry-edit flag like the others.
    // action="toggle-geometry-edit" resolves to CMD_TOGGLE_GEOMETRY_EDIT on click.
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_geometry_edit")))        b->on_draw = UIIcon_DrawGeometryEdit;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_transform")))
    {
        b->on_draw = UIIcon_DrawTransform;
        b->on_right_click = Toolbar_TransformRightClick; // right-click opens the snap and pivot options
    }
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_play")))
    {
        b->on_draw = UIIcon_DrawPlay;
        b->on_scroll = Toolbar_ScrollCyclePlayView; // wheel cycles the starting view
        b->on_right_click = Toolbar_PlayRightClick; // right-click opens the play profile
    }

    // File group glyphs (momentary quick-slot save / load).
    if ((b = PanelShared_Find(root, "Toolbar", "tool_save")))                   b->on_draw = UIIcon_DrawSave;
    if ((b = PanelShared_Find(root, "Toolbar", "tool_load")))                   b->on_draw = UIIcon_DrawLoad;

    // 2c) Hover-hint callbacks for the detail strip. The static wording is the hint= attribute in
    //     toolbar.xml; these hooks append only the live state/selection values.
    if (nudge_btn)      nudge_btn->on_hint = Toolbar_HintNudge;
    if (cell_paint_btn) cell_paint_btn->on_hint = Toolbar_HintCellPaint;
    if (spawn_btn)      spawn_btn->on_hint = Toolbar_HintSpawn;
    for (size_t i = 0; i < sizeof(toolbar_toggle_hints) / sizeof(toolbar_toggle_hints[0]); i++)
    {
        UIElement *toggle = PanelShared_Find(root, "Toolbar", toolbar_toggle_hints[i].element_id);
        if (toggle)
        {
            toggle->on_hint = Toolbar_HintOverlayToggle;
        }
    }
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_world_grid")))    b->on_hint = Toolbar_HintWorldGrid;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_geometry_edit"))) b->on_hint = Toolbar_HintGeometryEdit;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_transform")))     b->on_hint = Toolbar_HintTransform;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_play")))          b->on_hint = Toolbar_HintPlay;
    if ((b = PanelShared_Find(root, "Toolbar", "toggle_entity_hull")))   b->on_hint = Toolbar_HintColliderView;

    // 3) Final layout update over the host's valid coordinate space.
    UpdateUISpace(toolbar->root, toolbar->seed_box);
}

// Draw the toolbar (null-guarded so a load failure degrades to no rendering).
void DrawToolbar(void)
{
    if (!toolbar)
    {
        return;
    }

    ViewHostSystem_Draw(toolbar);
}

// Destroy the toolbar and clear its cached reference.
void DestroyToolbar(void)
{
    ViewHostSystem *panel = toolbar;
    toolbar = NULL;
    ViewHostSystem_Destroy(panel);
}

// Return the toolbar's root UIElement for input hit-testing, or NULL when not loaded.
UIElement *GetToolbarRoot(void)
{
    return toolbar ? toolbar->root : NULL;
}
