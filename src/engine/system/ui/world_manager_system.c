#include "system/ui/world_manager_system.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include "system/command_system.h"
#include "ui/ui_input.h"                         // HandleBtnSubmitClick (NEW WORLD)
#include "system/ui/ui_loader.h"
#include "system/ui/panel_shared.h"              // Flag families, header block, field lock, selection helpers
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/universe_system.h"
#include "system/viewport_system.h"
#include "ui/ui_constructors.h"
#include "world/universe.h"
#include "world/world3d.h"                       // World3d_SetOriginZ / SetScaleZ (a 3D world's vertical placement)
#include "world/target_resolver.h"               // TargetRef (selection payload)
#include "ui/binding.h"                          // BindingValue / BIND_*
#include "system/post_process.h"                 // WORLD_STYLE_* (per-world render style)
#include "system/style_catalogue.h"              // Style labels and count (the render-style chips)
#include "system/ui/component_cards.h"          // Shared component cards (SUN, AMBIENCE) and defaults
#include "colour/colour.h"                      // Colour_ParseText / Colour_FormatText (LOOK)
#include "entities/entity_registry.h"           // EntityRegistry_HasComponent (COMP view)

// ============================================================================
// Module State
// ============================================================================

static ViewHostSystem *s_wm_panel = NULL;
static ViewSelector *s_wm_selector = NULL;       // The world tab selector (NULL if allocation failed).

// View indices in markup order. 0..3 are the world tabs (option index == view index, which the
// selector relies on); the CELL view is reached only by selection.
enum
{
    WM_VIEW_PROPS = 0,
    WM_VIEW_COMP,   // The world's look and components (after PROPS)
    WM_VIEW_FLAGS,
    WM_VIEW_GRID,
    WM_VIEW_NEW,
    WM_VIEW_CELL,
};

#define WM_SHOWN_UNKNOWN (-2)                    // No layout applied yet.

static int s_wm_tab = WM_VIEW_PROPS;             // World tab remembered across cell / root selections.
static int s_wm_shown_view = WM_SHOWN_UNKNOWN;   // View currently shown.
static bool s_wm_world_fields_locked = false;    // Cached lock states, so types only change on a flip.
static bool s_wm_cell_fields_locked = false;
static TargetKind s_wm_chip_kind = TARGET_KIND_NONE; // Panel-local WORLDS / CELLS choice (never touches the set).

// Which world / cell the panel is showing this frame, resolved once per frame by
// WorldManager_ResolveTargets and read by every query.
typedef struct WMTargets
{
    TargetKind kind;        // TARGET_KIND_WORLD or TARGET_KIND_CELL (NONE before the first frame)
    int count;              // Members of the shown kind (1 for the context-world fallback)
    TargetRef primary;      // Last member of the shown kind (or the context world)
    bool from_context;      // True when no world / cell is selected and the context world is shown
    bool is_root;           // True when the single shown world is the root world
    bool is_3d;             // True when the shown (primary) world is a 3D world
    bool cells_3d;          // True when the shown kind is cells and EVERY selected cell belongs to a 3D world
    int world_count;        // Worlds in the SelectionSet
    int cell_count;         // Cells in the SelectionSet
} WMTargets;

static WMTargets s_wm_targets = {0};             // This frame's targets (read by the binding queries)

// Layout inputs; ApplyLayout only does work when this changes.
typedef struct WMLayoutSignature
{
    TargetKind kind;
    int count;
    int world_count;
    int cell_count;
    int deletable;
    bool is_root;
    bool is_3d; // The primary world's engine: the 3D-only fields (vector3 Origin, Gravity, Z scale) show only for a 3D world
    bool cells_3d; // Every selected cell is in a 3D world: the 2D-only cell fields and flags are hidden
} WMLayoutSignature;

static WMLayoutSignature s_wm_signature = {0};
static bool s_wm_signature_valid = false;

// Action code and chip payloads for the C-wired buttons.
static int s_wm_action_create_world = BUTTON_ACTION_CREATE_WORLD;
static const TargetKind s_wm_chip_kinds[2] = { TARGET_KIND_WORLD, TARGET_KIND_CELL };

// Render-style chip slots in the markup (wm_style_0 .. wm_style_25): slot i sets world style id i (0 inherit, then 1 +
// each catalogue index). s_wm_style_ids[i] == i is the click user data.
#define WM_STYLE_CHIP_COUNT (1 + STYLE_CATALOGUE_MAX)
static int s_wm_style_ids[WM_STYLE_CHIP_COUNT];

// UIElement references owned by the World Manager.
typedef struct WorldManagerUI
{
    PanelHeader header;             // world_header container + title + sub-line
    UIElement *kind_chips;          // chip row container (worlds + cells selected only)
    UIElement *kind_chip[2];        // WORLDS / CELLS chips (index matches s_wm_chip_kinds)
    UIElement *tab_container;       // the ViewSelector's container (hidden for a CELL kind)
    UIElement *delete_button;       // wm_delete_world (label reflects the shown worlds)
    UIElement *note[3];             // "values: primary only" notes: PROPS, GRID, CELL
    UIElement *world_fields[8];     // restitution, friction, basis u, basis v, origin (vector3), z scale, gravity (vector3), res (vector3) (lockable)
    UIElement *rows_2d[2];          // Rows shown only for a 2D world, swapped for their vector3 forms in a 3D world: Origin (PROPS), Res (GRID)
    UIElement *rows_3d[4];          // Rows shown only for a 3D world: vector3 Origin (PROPS), Z scale + its note, vector3 Res (GRID)
    UIElement *rows_new_2d[2];      // The vector2 Spawn and Res rows (NEW): shown while the 2D engine chip is lit
    UIElement *new_rows_3d[3];      // NEW view rows shown only while the 3D engine chip is lit: vector3 Spawn, Z scale, vector3 Res
    UIElement *new_gravity_field;   // The NEW view's one vector3 Gravity (both chips use it; x is locked while the 2D chip is lit)
    UIElement *cell_fields[2];      // warp u, warp v (lockable)
    UIElement *cell_rows_2d[4];     // CELL rows a 3D world's cells do not use: value, fill, warp u, warp v (hidden for 3D cells)
    UIElement *cell_flags_2d[3];    // CELL flag buttons a 3D world does not honour: walkable, hazard, spawn (only SOLID counts in 3D)
} WorldManagerUI;

static WorldManagerUI s_wm_ui = {0};

// Flag definitions (markup id + bit) and their bound controls (wired in WorldManager_RegisterElements).
static FlagButton s_wm_world_flags[2] = {
    {"wm_world_visible", WORLD_FLAG_VISIBLE, NULL},
    {"wm_world_drag", WORLD_FLAG_DRAGGABLE, NULL},
};
static FlagButton s_wm_cell_flags[4] = {
    {"wm_cell_solid", CELL_FLAG_SOLID, NULL},
    {"wm_cell_walkable", CELL_FLAG_WALKABLE, NULL},
    {"wm_cell_hazard", CELL_FLAG_HAZARDOUS, NULL},
    {"wm_cell_spawn", CELL_FLAG_SPAWNABLE, NULL},
};

// ============================================================================
// Target resolution
// ============================================================================

// Work out what the panel shows. Worlds and cells in the SelectionSet win; with neither, the context
// world is shown (so an entity selection shows its own world and an empty selection shows ROOT).
// When both worlds and cells are selected, the chips choose the kind. That choice is panel-local
// (s_wm_chip_kind) and never reorders the set, because the context world follows the set's primary.
// Defaults to the kind of the first world / cell member, and resets whenever only one kind remains.
// Never uses the context world while the set holds a world, as it could belong to another kind.
static void WorldManager_ResolveTargets(WMTargets *out)
{
    memset(out, 0, sizeof(*out));
    out->world_count = PanelShared_CountKind(TARGET_KIND_WORLD);
    out->cell_count = PanelShared_CountKind(TARGET_KIND_CELL);

    if (out->world_count > 0 && out->cell_count > 0)
    {
        if (s_wm_chip_kind != TARGET_KIND_WORLD && s_wm_chip_kind != TARGET_KIND_CELL)
        {
            // Unset: take the kind of the first world / cell member in selection order.
            int count = SelectionSet_Count();
            for (int i = 0; i < count; i++)
            {
                TargetRef ref;
                if (SelectionSet_Get(i, &ref) && (ref.kind == TARGET_KIND_WORLD || ref.kind == TARGET_KIND_CELL))
                {
                    s_wm_chip_kind = ref.kind;
                    break;
                }
            }
        }
        out->kind = s_wm_chip_kind;
    }
    else
    {
        s_wm_chip_kind = TARGET_KIND_NONE; // Only one kind present: recompute the default next time.
        out->kind = (out->cell_count > 0) ? TARGET_KIND_CELL : TARGET_KIND_WORLD;
    }

    if (out->kind == TARGET_KIND_WORLD && out->world_count == 0)
    {
        // Nothing world-like selected: show the context world as a single target.
        out->from_context = true;
        out->count = 1;
        out->primary = (TargetRef){ .kind = TARGET_KIND_WORLD,
                                    .as.world_id = UIState_GetContextWorldId() };
    }
    else
    {
        out->count = (out->kind == TARGET_KIND_WORLD) ? out->world_count : out->cell_count;
        PanelShared_PrimaryOfKind(out->kind, &out->primary);
    }

    out->is_root = out->kind == TARGET_KIND_WORLD && out->count == 1 &&
                   Universe_IsRootWorldId(&G_Universe, out->primary.as.world_id);
    // The primary world's engine decides whether the 3D-only fields show.
    const World *primary_world =
        (out->kind == TARGET_KIND_WORLD) ? Universe_GetWorldById(&G_Universe, out->primary.as.world_id) : NULL;
    out->is_3d = primary_world && primary_world->kind == WORLD_KIND_3D;

    // Cells of 3D worlds: the 3D engine reads only a cell's presence, SOLID flag and tile (colour / texture), so the
    // 2D-only cell fields hide when every selected cell is in a 3D world (a mixed selection keeps them, for its 2D cells).
    if (out->kind == TARGET_KIND_CELL && out->cell_count > 0)
    {
        bool all_3d = true;
        const int selected = SelectionSet_Count();
        for (int i = 0; i < selected && all_3d; i++)
        {
            TargetRef ref;
            if (!SelectionSet_Get(i, &ref) || ref.kind != TARGET_KIND_CELL)
            {
                continue;
            }
            const World *cell_world = Universe_GetWorldById(&G_Universe, ref.as.cell.world_id);
            all_3d = cell_world && cell_world->kind == WORLD_KIND_3D;
        }
        out->cells_3d = all_3d;
    }
}

// The primary shown world, or NULL when the panel shows cells or the ref is stale.
static World *WorldManager_PrimaryWorld(const WMTargets *targets)
{
    if (targets->kind != TARGET_KIND_WORLD)
    {
        return NULL;
    }
    return Universe_GetWorldById(&G_Universe, targets->primary.as.world_id);
}

// True when a world id may be offered for deletion: a valid id that is not the root world.
static bool WorldManager_IsDeletableWorldId(EntityId world_id)
{
    return world_id != INVALID_ENTITY_ID && !Universe_IsRootWorldId(&G_Universe, world_id);
}

// Collect the nested world ids the DELETE WORLD button would delete: the selected worlds, or the
// context world when it is shown by fallback. Root is never deletable. Returns the count.
static int WorldManager_CollectDeletableWorlds(const WMTargets *targets, EntityId *world_ids, int capacity)
{
    int total = 0;
    if (targets->kind != TARGET_KIND_WORLD)
    {
        return 0;
    }
    if (targets->from_context)
    {
        if (WorldManager_IsDeletableWorldId(targets->primary.as.world_id) && capacity > 0)
        {
            world_ids[total++] = targets->primary.as.world_id;
        }
        return total;
    }

    int count = SelectionSet_Count();
    for (int i = 0; i < count && total < capacity; i++)
    {
        TargetRef ref;
        if (SelectionSet_Get(i, &ref) && ref.kind == TARGET_KIND_WORLD && WorldManager_IsDeletableWorldId(ref.as.world_id))
        {
            world_ids[total++] = ref.as.world_id;
        }
    }
    return total;
}

// ============================================================================
// Binding queries and writes
// ============================================================================

// Field keys carried by the binding queries / writes below.
typedef enum WMField
{
    WM_FIELD_HEADER_TITLE,
    WM_FIELD_HEADER_SUB,
    WM_FIELD_ORIGIN,
    WM_FIELD_PARENT,
    WM_FIELD_RES,
    WM_FIELD_OBJECTS,
    WM_FIELD_RESTITUTION,
    WM_FIELD_FRICTION,
    WM_FIELD_BASIS_U,
    WM_FIELD_BASIS_V,
    WM_FIELD_ORIGIN3,       // A 3D world's origin as one vector: x, y placement in the parent (read-only) and z, the root height of local z = 0
    WM_FIELD_NEW_SPAWN3,    // The NEW view's 3D spawn: next_spawn x, y and next_origin_z
    WM_FIELD_SCALE_Z,       // A 3D world's z multiplier on |basis u|
    WM_FIELD_GRAVITY3,      // A world's gravity as one vector: x (3D only; locked at 0 in 2D), y (world->gravity), z (-height_gravity, so down is negative)
    WM_FIELD_NEW_GRAVITY3,  // The NEW view's gravity vector: the lit engine chip's creation params (next_gravity3 for 3D; next_gravity / next_height_gravity for 2D)
    WM_FIELD_RES3,          // A 3D world's resolution as one vector: columns, rows (read-only: the grid grows by painting) and layers
    WM_FIELD_NEW_RES3,      // The NEW view's 3D resolution: next_resolution x, y and next_layers
    WM_FIELD_CELL_INDEX,
    WM_FIELD_CELL_OCCU,
    WM_FIELD_CELL_VALUE,
    WM_FIELD_CELL_FILL,
    WM_FIELD_CELL_TILE,
    WM_FIELD_CELL_WARP_U,
    WM_FIELD_CELL_WARP_V,
    WM_FIELD_LOOK_FILL,     // The world's fill colour (default cells), colour text
    WM_FIELD_LOOK_LINE,     // The world's grid line colour, colour text
} WMField;

// Panel-owned backing text for the string results (the returned pointers must outlive the call).
static char s_wm_header_title_text[48];
static char s_wm_header_sub_text[64];
static char s_wm_res_text[24];
static char s_wm_parent_text[40];
static char s_wm_look_text[2][16]; // LOOK Fill / Line display text
// What an unset root LOOK colour reads as, and the text that resets one (the UI palette's colour is then drawn).
#define WM_LOOK_AUTO_TEXT "auto"
// The LOOK field labels (the label cell of each TextField row), renamed for the root world in ApplyLayout.
static UIElement *s_wm_look_labels[2];

// A neutral "no value" result; BIND_STRING (never BIND_NONE) so stale text is cleared.
static BindingValue WorldManager_Text(const char *text)
{
    return (BindingValue){ .type = BIND_STRING, .as.s = text };
}

// Header query: the title / sub-line for the shown world or cell. Stale refs print "-" rather than
// being dereferenced.
static BindingValue WorldManager_QueryHeader(const WMTargets *targets, bool want_sub)
{
    char *out = want_sub ? s_wm_header_sub_text : s_wm_header_title_text;
    size_t out_bytes = want_sub ? sizeof(s_wm_header_sub_text) : sizeof(s_wm_header_title_text);
    out[0] = '\0';

    if (targets->kind == TARGET_KIND_NONE)
    {
        snprintf(out, out_bytes, "-");
    }
    else if (targets->count > 1)
    {
        snprintf(out, out_bytes, want_sub ? "applies to all shown" : "EDITING %d SELECTED", targets->count);
    }
    else if (targets->kind == TARGET_KIND_WORLD)
    {
        // Worlds are labelled by their registry slot (the TREE view's number); the i/N ordinal in the
        // sub-line is display-only and comes from the world's current array position.
        EntityId world_id = targets->primary.as.world_id;
        World *world = WorldManager_PrimaryWorld(targets);
        bool root = Universe_IsRootWorldId(&G_Universe, world_id);
        if (!want_sub)
        {
            if (root)
            {
                snprintf(out, out_bytes, "ROOT WORLD");
            }
            else
            {
                snprintf(out, out_bytes, "WORLD #%u", (unsigned)EntityId_GetSlotIndex(world_id));
            }
        }
        else if (!world)
        {
            snprintf(out, out_bytes, "-");
        }
        else if (root)
        {
            snprintf(out, out_bytes, "objects %d", World_BodyCount(world));
        }
        else
        {
            // A 3D world says so (its engine is otherwise not visible in the panel).
            snprintf(out, out_bytes, "%d/%d  res %dx%d  objects %d%s",
                     Universe_GetWorldIndexById(&G_Universe, world_id) + 1, GetWorldCount(),
                     (int)world->grid_space.space.columns, (int)world->grid_space.space.rows,
                     World_BodyCount(world), world->kind == WORLD_KIND_3D ? "  3D" : "");
        }
    }
    else
    {
        TargetRef ref = targets->primary;
        if (!want_sub)
        {
            snprintf(out, out_bytes, "CELL (%d,%d)", ref.as.cell.lattice_x, ref.as.cell.lattice_y);
        }
        else
        {
            // The owning world reads ROOT for the root world, else its registry slot number.
            char world_label[16];
            if (Universe_IsRootWorldId(&G_Universe, ref.as.cell.world_id))
            {
                snprintf(world_label, sizeof(world_label), "ROOT");
            }
            else
            {
                snprintf(world_label, sizeof(world_label), "%u", (unsigned)EntityId_GetSlotIndex(ref.as.cell.world_id));
            }
            Cell *cell = UIState_ResolveCellRef(ref);
            if (cell)
            {
                snprintf(out, out_bytes, "world %s  tile %d", world_label, (int)cell->tile_type);
            }
            else
            {
                snprintf(out, out_bytes, "world %s  tile -", world_label);
            }
        }
    }
    return WorldManager_Text(out);
}

// Query for a world field of the primary shown world. For the root world, origin, host, restitution and
// friction read "N/A"; its object count, resolution, basis and gravities are real.
static BindingValue WorldManager_QueryWorldField(const WMTargets *targets, WMField field)
{
    World *world = WorldManager_PrimaryWorld(targets);
    if (!world)
    {
        return WorldManager_Text("-");
    }
    if (field == WM_FIELD_OBJECTS)
    {
        return (BindingValue){ .type = BIND_INT, .as.i = World_BodyCount(world) };
    }
    // The root world has no placement in a parent and no body of its own (restitution, friction), so those read
    // "N/A". Its resolution, basis and gravities are real and show read-only (the fields are locked for the root).
    bool is_root = Universe_IsRootWorldId(&G_Universe, targets->primary.as.world_id);
    if (is_root && (field == WM_FIELD_ORIGIN || field == WM_FIELD_ORIGIN3 || field == WM_FIELD_PARENT || field == WM_FIELD_RESTITUTION ||
                    field == WM_FIELD_FRICTION))
    {
        return WorldManager_Text("N/A");
    }

    switch (field)
    {
    case WM_FIELD_ORIGIN:
        // Parent-local: the origin is in the HOSTING world's lattice units (universe units for a root-level world).
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = world->uni_coords_center };
    case WM_FIELD_PARENT:
    {
        // Hosting world and nesting depth, compact so it fits the value field: "ROOT d1" or "W#n d2".
        EntityId parent_id = Universe_GetWorldParentId(&G_Universe, targets->primary.as.world_id);
        int depth = Universe_GetDepth(&G_Universe, targets->primary.as.world_id);
        if (parent_id == INVALID_ENTITY_ID || Universe_IsRootWorldId(&G_Universe, parent_id))
        {
            snprintf(s_wm_parent_text, sizeof(s_wm_parent_text), "ROOT d%d", depth);
        }
        else
        {
            snprintf(s_wm_parent_text, sizeof(s_wm_parent_text), "W#%u d%d",
                     (unsigned)EntityId_GetSlotIndex(parent_id), depth);
        }
        return WorldManager_Text(s_wm_parent_text);
    }
    case WM_FIELD_RES:
        // A 3D world's resolution has a third number, its layers (its height in cells).
        if (World_As3d(world))
        {
            snprintf(s_wm_res_text, sizeof(s_wm_res_text), "%dx%dx%d", (int)world->grid_space.space.columns,
                     (int)world->grid_space.space.rows, World_As3d(world)->layers);
        }
        else
        {
            snprintf(s_wm_res_text, sizeof(s_wm_res_text), "%dx%d", (int)world->grid_space.space.columns,
                     (int)world->grid_space.space.rows);
        }
        return WorldManager_Text(s_wm_res_text);
    case WM_FIELD_GRAVITY3:
        // The real signed vector (as the Velocity / Position rows): the stored height gravity is positive for down,
        // so z shows its negation (ordinary down gravity reads z = -9.8). A 2D world has no x gravity, so x is 0.
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = { World_As3d(world) ? World_As3d(world)->gravity_x : 0.0f,
                                          world->gravity, -world->height_gravity } };
    case WM_FIELD_RESTITUTION:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = world->grid_space.object.restitution };
    case WM_FIELD_FRICTION:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = world->grid_space.object.friction };
    case WM_FIELD_BASIS_U:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = world->grid_space.space.frame.basis.u };
    case WM_FIELD_BASIS_V:
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = world->grid_space.space.frame.basis.v };
    case WM_FIELD_RES3:
        // Only a 3D world has layers; the row is hidden otherwise, so "-" is a stale-frame guard.
        if (!World_As3d(world))
        {
            return WorldManager_Text("-");
        }
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = { (float)world->grid_space.space.columns, (float)world->grid_space.space.rows,
                                          (float)World_As3d(world)->layers } };
    case WM_FIELD_ORIGIN3:
    case WM_FIELD_SCALE_Z:
        // Only a 3D world has a vertical placement; the rows are hidden otherwise, so "-" is a stale-frame guard.
        if (!World_As3d(world))
        {
            return WorldManager_Text("-");
        }
        if (field == WM_FIELD_ORIGIN3)
        {
            // One vector: the parent-local placement (as the 2D Origin row) with the height of local z = 0 as z.
            return (BindingValue){ .type = BIND_VECTOR3D,
                                   .as.v3 = { world->uni_coords_center.x, world->uni_coords_center.y,
                                              World_As3d(world)->origin_z } };
        }
        return (BindingValue){ .type = BIND_FLOAT, .as.f = World_As3d(world)->scale_z };
    default:
        return WorldManager_Text("-");
    }
}

// Query for a cell field of the primary shown cell. A stale cell prints "-", except the warp fields,
// which show the identity component so an inert value is displayed rather than stale data.
static BindingValue WorldManager_QueryCellField(const WMTargets *targets, WMField field)
{
    Cell *cell = (targets->kind == TARGET_KIND_CELL) ? UIState_ResolveCellRef(targets->primary) : NULL;
    if (field == WM_FIELD_CELL_WARP_U || field == WM_FIELD_CELL_WARP_V)
    {
        bool is_u = (field == WM_FIELD_CELL_WARP_U);
        Vector2d v = is_u ? (Vector2d){1.0f, 0.0f} : (Vector2d){0.0f, 1.0f};
        if (cell)
        {
            v = is_u ? cell->warp_basis.u : cell->warp_basis.v;
        }
        return (BindingValue){ .type = BIND_VECTOR2D, .as.v = v };
    }
    if (!cell)
    {
        return WorldManager_Text("-");
    }

    switch (field)
    {
    case WM_FIELD_CELL_INDEX:
        return (BindingValue){ .type = BIND_INT, .as.i = UIState_GetCellIndexForRef(targets->primary) };
    case WM_FIELD_CELL_OCCU:
        return (BindingValue){ .type = BIND_INT, .as.i = UIState_GetCellOccupancyForRef(targets->primary) };
    case WM_FIELD_CELL_VALUE:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = cell->value };
    case WM_FIELD_CELL_FILL:
        // Fill has no backing data yet; it reads zero as the old Cell view did.
        return (BindingValue){ .type = BIND_FLOAT, .as.f = 0.0f };
    case WM_FIELD_CELL_TILE:
        return (BindingValue){ .type = BIND_INT, .as.i = cell->tile_type };
    default:
        return WorldManager_Text("-");
    }
}

// Single query entry point for every World Manager binding (key is a WMField). Reads the targets
// resolved at the top of this frame's draw.
static BindingValue WorldManager_Query(int key)
{
    const WMTargets *targets = &s_wm_targets;
    WMField field = (WMField)key;
    switch (field)
    {
    case WM_FIELD_HEADER_TITLE:
        return WorldManager_QueryHeader(targets, false);
    case WM_FIELD_HEADER_SUB:
        return WorldManager_QueryHeader(targets, true);
    case WM_FIELD_NEW_SPAWN3:
        // The next world's spawn: the 2D spawn point and the next 3D world's height, shown as one vector.
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = { G_Universe.next_spawn.x, G_Universe.next_spawn.y, G_Universe.next_origin_z } };
    case WM_FIELD_NEW_RES3:
        // The next 3D world's resolution: the 2D Res (columns, rows) and its layers, shown as one vector.
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = { G_Universe.next_resolution.x, G_Universe.next_resolution.y,
                                          (float)G_Universe.next_layers } };
    case WM_FIELD_NEW_GRAVITY3:
        // The next world's gravity vector for the lit engine chip. 3D: exactly as stored (z is already signed). 2D: x is
        // locked at 0, y is the in-plane pull and z the signed height pull (the stored one is positive for down).
        if (G_Universe.next_kind == WORLD_KIND_3D)
        {
            return (BindingValue){ .type = BIND_VECTOR3D, .as.v3 = G_Universe.next_gravity3 };
        }
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = { 0.0f, G_Universe.next_gravity, -G_Universe.next_height_gravity } };
    case WM_FIELD_CELL_INDEX:
    case WM_FIELD_CELL_OCCU:
    case WM_FIELD_CELL_VALUE:
    case WM_FIELD_CELL_FILL:
    case WM_FIELD_CELL_TILE:
    case WM_FIELD_CELL_WARP_U:
    case WM_FIELD_CELL_WARP_V:
        return WorldManager_QueryCellField(targets, field);
    case WM_FIELD_LOOK_FILL:
    case WM_FIELD_LOOK_LINE:
    {
        // The world's own colours, the root's included; "-" with no world shown. The root's colours are the scene
        // background and universe grid line, and an unset one (alpha 0) follows the UI palette: it reads "auto".
        World *world = WorldManager_PrimaryWorld(targets);
        if (!world)
        {
            return WorldManager_Text("-");
        }
        int slot = (field == WM_FIELD_LOOK_FILL) ? 0 : 1;
        ColourRgba colour = slot == 0 ? world->grid_space.colour_fill : world->grid_space.colour_line;
        if (targets->is_root && colour.a == 0)
        {
            return WorldManager_Text(WM_LOOK_AUTO_TEXT);
        }
        Colour_FormatText(colour, s_wm_look_text[slot], sizeof s_wm_look_text[0]);
        return WorldManager_Text(s_wm_look_text[slot]);
    }
    default:
        return WorldManager_QueryWorldField(targets, field);
    }
}

// Commit path for the editable fields (gravity, restitution, friction, basis, cell warp): called by
// the binding core when a SAFE_IO textbox commits. Returning false makes the core revert the field,
// so a bad value, a root / stale target or a rejected basis leaves the data untouched. Only a single
// target is editable (multi-select locks the fields), and the targets are re-resolved fresh.
static bool WorldManager_Write(int key, BindingValue value)
{
    // The NEW view's 3D spawn is not a world field: it edits the creation parameters, so it needs no target. The
    // setters' clamp is applied when the world is made (Universe_CreateWorld), as for the old separate Spawn z row.
    if ((WMField)key == WM_FIELD_NEW_SPAWN3)
    {
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        G_Universe.next_spawn = (Vector2d){ value.as.v3.x, value.as.v3.y };
        G_Universe.next_origin_z = value.as.v3.z;
        return true;
    }
    // Likewise the NEW view's 3D resolution: x, y are the shared next resolution, z the layers (whole cells; clamped when
    // the world is made).
    if ((WMField)key == WM_FIELD_NEW_RES3)
    {
        if (value.type != BIND_VECTOR3D || !(value.as.v3.x >= 1.0f) || !(value.as.v3.y >= 1.0f) ||
            !(value.as.v3.z >= 1.0f) || !(value.as.v3.z <= (float)WORLD3D_LAYERS_MAX))
        {
            return false;
        }
        G_Universe.next_resolution = (Vector2d){ value.as.v3.x, value.as.v3.y };
        G_Universe.next_layers = World3d_ClampLayers((int)lroundf(value.as.v3.z));
        return true;
    }
    // Likewise the NEW view's gravity: creation parameters of the lit engine chip (a 3D x is clamped when the world is made).
    if ((WMField)key == WM_FIELD_NEW_GRAVITY3)
    {
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        if (G_Universe.next_kind == WORLD_KIND_3D)
        {
            G_Universe.next_gravity3 = value.as.v3;
        }
        else
        {
            // 2D: x is locked (an edit of it is ignored); y is the in-plane pull, z the signed height pull.
            G_Universe.next_gravity = value.as.v3.y;
            G_Universe.next_height_gravity = -value.as.v3.z;
        }
        return true;
    }

    WMTargets targets;
    WorldManager_ResolveTargets(&targets);
    if (targets.count != 1)
    {
        return false;
    }

    WMField field = (WMField)key;
    if (field == WM_FIELD_CELL_WARP_U || field == WM_FIELD_CELL_WARP_V)
    {
        Cell *cell = (targets.kind == TARGET_KIND_CELL) ? UIState_ResolveCellRef(targets.primary) : NULL;
        if (!cell || value.type != BIND_VECTOR2D)
        {
            return false;
        }
        if (field == WM_FIELD_CELL_WARP_U)
        {
            cell->warp_basis.u = value.as.v;
        }
        else
        {
            cell->warp_basis.v = value.as.v;
        }
        return true;
    }

    // LOOK: the world's colours (#RRGGBB, #RRGGBBAA or a palette name), the root world's included.
    if (field == WM_FIELD_LOOK_FILL || field == WM_FIELD_LOOK_LINE)
    {
        World *look_world = (targets.kind == TARGET_KIND_WORLD) ? WorldManager_PrimaryWorld(&targets) : NULL;
        if (!look_world || value.type != BIND_STRING)
        {
            return false;
        }
        // The root's colours may be reset to "auto" (unset: alpha 0, the UI palette's colour is drawn).
        ColourRgba parsed;
        bool is_root = Universe_IsRootWorldId(&G_Universe, look_world->grid_space.object.id);
        if (is_root && !strcmp(value.as.s, WM_LOOK_AUTO_TEXT))
        {
            parsed = COLOURLESS_RGBA;
        }
        else if (!Colour_ParseText(value.as.s, &parsed))
        {
            return false;
        }
        if (field == WM_FIELD_LOOK_FILL)
        {
            look_world->grid_space.colour_fill = parsed;
        }
        else
        {
            look_world->grid_space.colour_line = parsed;
        }
        return true;
    }

    // World fields: nested worlds only (root is read-only).
    EntityId world_id = targets.primary.as.world_id;
    World *world = (targets.kind == TARGET_KIND_WORLD && !Universe_IsRootWorldId(&G_Universe, world_id))
                         ? Universe_GetWorldById(&G_Universe, world_id)
                         : NULL;
    if (!world)
    {
        return false;
    }

    switch (field)
    {
    case WM_FIELD_RESTITUTION:
    case WM_FIELD_FRICTION:
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        if (field == WM_FIELD_RESTITUTION)
        {
            world->grid_space.object.restitution = value.as.f;
        }
        else
        {
            world->grid_space.object.friction = value.as.f;
        }
        return true;

    case WM_FIELD_BASIS_U:
    case WM_FIELD_BASIS_V:
    {
        if (value.type != BIND_VECTOR2D)
        {
            return false;
        }
        // The basis is validated before anything is stored, so a rejected (degenerate) basis leaves
        // the world untouched and the field reverts.
        Basis2d current = world->grid_space.space.frame.basis;
        Vector2d new_u = (field == WM_FIELD_BASIS_U) ? value.as.v : current.u;
        Vector2d new_v = (field == WM_FIELD_BASIS_V) ? value.as.v : current.v;
        return Universe_SetWorldBasis(&G_Universe, world_id, new_u, new_v);
    }

    case WM_FIELD_ORIGIN3:
        // Only z is stored: x, y are the parent-local placement, set by dragging the world or the NEW view, so they
        // are drawn read-only (readonly_components) and an edit of them is ignored; the field then shows the real
        // values again. z goes through the setter (one validated path): a non-finite value is refused and the field
        // reverts.
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        return World3d_SetOriginZ(World_As3d(world), value.as.v3.z);

    case WM_FIELD_GRAVITY3:
        // All three components are validated before any is stored, so a bad one leaves the world untouched and the
        // field reverts. In a 3D world x goes through the setter (clamped); a 2D world has no x gravity (its x is
        // drawn read-only), so an edit of it is ignored. y is the in-plane pull and z the height pull, stored
        // positive for down (the row shows the real signed vector).
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        if (World_As3d(world) && !World3d_SetGravityX(World_As3d(world), value.as.v3.x))
        {
            return false;
        }
        world->gravity = value.as.v3.y;
        world->height_gravity = -value.as.v3.z;
        return true;
    case WM_FIELD_RES3:
        // Only z, the layers, is stored: columns and rows follow the painted grid, so they are drawn read-only and an
        // edit of them is ignored. Whole cells, through the setter (clamped); a value that is not finite reverts.
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.z))
        {
            return false;
        }
        return World3d_SetLayers(World_As3d(world), (int)lroundf(fmaxf(value.as.v3.z, 1.0f)));
    case WM_FIELD_SCALE_Z:
        // Through the setter (one validated path): a z scale outside its range is clamped and the field then shows
        // the clamped value.
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        return World3d_SetScaleZ(World_As3d(world), value.as.f);

    default:
        return false;
    }
}

// ============================================================================
// UI Loader Resolvers (Application-Specific)
// ============================================================================

// Resolve a world-manager view-type string to its ViewType code. The application owns the enum
// names so the loader stays domain-free. An unrecognised string reports failure and defaults to
// the first view.
static ViewType WorldManager_ResolveViewType(const char *type_string, bool *resolved,
                                             UILoaderContext *ctx)
{
    (void)ctx;
    static const struct { const char *name; ViewType type; } views[] = {
        {"WORLD_MANAGER_PROPS_VIEW", WORLD_MANAGER_PROPS_VIEW},
        {"WORLD_MANAGER_FLAGS_VIEW", WORLD_MANAGER_FLAGS_VIEW},
        {"WORLD_MANAGER_GRID_VIEW", WORLD_MANAGER_GRID_VIEW},
        {"WORLD_MANAGER_NEW_VIEW", WORLD_MANAGER_NEW_VIEW},
        {"WORLD_MANAGER_CELL_VIEW", WORLD_MANAGER_CELL_VIEW},
        {"WORLD_MANAGER_COMP_VIEW", WORLD_MANAGER_COMP_VIEW},
    };

    if (resolved)
    {
        *resolved = true;
    }
    for (size_t i = 0; type_string && i < ARRAY_COUNT(views); i++)
    {
        if (!strcmp(type_string, views[i].name))
        {
            return views[i].type;
        }
    }

    // Unrecognised: report failure and default to the first world-manager view.
    if (resolved)
    {
        *resolved = false;
    }
    return WORLD_MANAGER_PROPS_VIEW;
}

// Resolve action strings to command codes (adapter for CommandSystem_ResolveString). Supplied to
// the loader for parity with the other panels; the buttons here are wired in C.
static int WorldManager_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)ctx;
    return CommandSystem_ResolveString(cmd_string);
}

// Resolve a binding= name to a query source (and a write sink for the editable fields).
static UIBinding WorldManager_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    static const struct
    {
        const char *name;
        WMField key;
        BindingValueType type; // Advisory display type; also the parse type for editable fields.
        bool writable;
    } bindings[] = {
        {"wm.header.title",       WM_FIELD_HEADER_TITLE,   BIND_STRING,   false},
        {"wm.header.sub",         WM_FIELD_HEADER_SUB,     BIND_STRING,   false},
        {"wm.world.origin",       WM_FIELD_ORIGIN,         BIND_VECTOR2D, false},
        {"wm.world.parent",       WM_FIELD_PARENT,         BIND_STRING,   false},
        {"wm.world.res",          WM_FIELD_RES,            BIND_STRING,   false},
        {"wm.world.objects",      WM_FIELD_OBJECTS,        BIND_INT,      false},

        {"wm.world.restitution",  WM_FIELD_RESTITUTION,    BIND_FLOAT,    true},
        {"wm.world.friction",     WM_FIELD_FRICTION,       BIND_FLOAT,    true},
        {"wm.world.basis_u",      WM_FIELD_BASIS_U,        BIND_VECTOR2D, true},
        {"wm.world.basis_v",      WM_FIELD_BASIS_V,        BIND_VECTOR2D, true},
        {"wm.world.origin3",      WM_FIELD_ORIGIN3,        BIND_VECTOR3D, true},
        {"wm.new.spawn3",         WM_FIELD_NEW_SPAWN3,     BIND_VECTOR3D, true},
        {"wm.world.scale_z",      WM_FIELD_SCALE_Z,        BIND_FLOAT,    true},
        {"wm.world.gravity3",     WM_FIELD_GRAVITY3,       BIND_VECTOR3D, true},
        {"wm.new.gravity3",       WM_FIELD_NEW_GRAVITY3,   BIND_VECTOR3D, true},
        {"wm.world.res3",         WM_FIELD_RES3,           BIND_VECTOR3D, true},
        {"wm.new.res3",           WM_FIELD_NEW_RES3,       BIND_VECTOR3D, true},
        {"wm.cell.index",         WM_FIELD_CELL_INDEX,     BIND_INT,      false},
        {"wm.cell.occu",          WM_FIELD_CELL_OCCU,      BIND_INT,      false},
        {"wm.cell.value",         WM_FIELD_CELL_VALUE,     BIND_FLOAT,    false},
        {"wm.cell.fill",          WM_FIELD_CELL_FILL,      BIND_FLOAT,    false},
        {"wm.cell.tile",          WM_FIELD_CELL_TILE,      BIND_INT,      false},
        {"wm.cell.warp_u",        WM_FIELD_CELL_WARP_U,    BIND_VECTOR2D, true},
        {"wm.cell.warp_v",        WM_FIELD_CELL_WARP_V,    BIND_VECTOR2D, true},
        {"wm.look.fill",          WM_FIELD_LOOK_FILL,      BIND_STRING,   true},
        {"wm.look.line",          WM_FIELD_LOOK_LINE,      BIND_STRING,   true},
    };

    for (size_t i = 0; binding_string && i < ARRAY_COUNT(bindings); i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = WorldManager_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? WorldManager_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// ============================================================================
// COMP view: the world's components
// ============================================================================

// One world component type in the COMP view: its ATTACHED card and its AVAILABLE row (exactly one is shown).
typedef struct WMComponentSection
{
    EntityComponentType type;
    const char *key;      // Markup id suffix ("sun" -> wm_sec_sun, wm_avail_sun, wm_btn_sun ...)
    UIElement *attached;  // wm_sec_<key>: the card with its fields (shown while the world has the component)
    UIElement *available; // wm_avail_<key>: the ADD row (shown while it does not)
} WMComponentSection;

static WMComponentSection s_wm_comp_sections[] = {
    {ENTITY_COMPONENT_SUN, "sun", NULL, NULL},
    {ENTITY_COMPONENT_AMBIENCE, "ambience", NULL, NULL},
};
static UIElement *s_wm_comp_attached_empty = NULL; // "none attached"
static UIElement *s_wm_comp_avail_empty = NULL;    // "all attached"
static UIElement *s_wm_sun_fields[COMPONENT_CARD_SUN_FIELDS];
static UIElement *s_wm_ambience_fields[COMPONENT_CARD_AMBIENCE_FIELDS];

// The id the shared component cards act on in this panel: the primary shown world (INVALID_ENTITY_ID with none).
static EntityId WorldManager_CardTarget(void)
{
    return (s_wm_targets.kind == TARGET_KIND_WORLD && s_wm_targets.count > 0) ? s_wm_targets.primary.as.world_id
                                                                               : INVALID_ENTITY_ID;
}

// ADD (Available row) or REMOVE (Attached card header): attach the component with its defaults to the primary shown
// world, or remove it. Goes through the command queue like the Entity Manager's buttons. The section arrives through
// interaction_user_data; the button's own text says which it is.
static void HandleWorldComponentClick(UIElement *button)
{
    const WMComponentSection *section = button ? (const WMComponentSection *)button->interaction_user_data : NULL;
    EntityId world_id = WorldManager_CardTarget();
    if (!section || world_id == INVALID_ENTITY_ID)
    {
        return;
    }
    if (EntityRegistry_HasComponent(world_id, section->type))
    {
        EnqueueRemoveComponent(world_id, section->type);
        return;
    }
    EntityComponent component = {0};
    if (ComponentCards_BuildDefault(section->type, &component))
    {
        EnqueueAttachComponent(world_id, &component);
    }
}

// Show each world component's Attached card or Available row, by whether the primary shown world has it, and the two
// empty-state lines. Cheap (a few presence checks); runs every draw, so an ADD shows as soon as its command drains.
static void WorldManager_RefreshComponents(void)
{
    EntityId world_id = WorldManager_CardTarget();
    int attached = 0;
    int available = 0;
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_comp_sections); i++)
    {
        WMComponentSection *section = &s_wm_comp_sections[i];
        bool has = world_id != INVALID_ENTITY_ID && EntityRegistry_HasComponent(world_id, section->type);
        bool can_add = world_id != INVALID_ENTITY_ID && !has;
        SetEnabledState(section->attached, has);
        SetEnabledState(section->available, can_add);
        attached += has ? 1 : 0;
        available += can_add ? 1 : 0;
    }
    SetEnabledState(s_wm_comp_attached_empty, attached == 0);
    SetEnabledState(s_wm_comp_avail_empty, available == 0);
}

// ============================================================================
// Click handlers
// ============================================================================

// Click a kind chip: record the panel-local kind. This never touches the SelectionSet (the context
// world follows the set's primary, so reordering it would change the world being shown elsewhere).
static void HandleKindChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        s_wm_chip_kind = *(const TargetKind *)chip->interaction_user_data;
    }
}

// Click a render-style chip: set that style on every shown world (the selected worlds, or the context world when none is
// selected). The chip colours follow on the next draw. The root world has no style and is never in the list.
static void HandleStyleChipClick(UIElement *chip)
{
    if (!chip || !chip->interaction_user_data)
    {
        return;
    }
    int style_id = *(const int *)chip->interaction_user_data;
    // The collector returns world IDS (stable entity ids), not array indices, so they are resolved by id.
    EntityId world_ids[UNIVERSE_MAX_WORLDS];
    int count = WorldManager_CollectDeletableWorlds(&s_wm_targets, world_ids, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < count; i++)
    {
        World *world = Universe_GetWorldById(&G_Universe, world_ids[i]);
        if (world)
        {
            world->style_id = style_id;
        }
    }
}

// Query for a render-style chip's highlight (the key is its world style id): 1 while it is the shown world's style, which
// the binding refresh shows as ACTIVE, else 0 (also with no world shown).
static BindingValue WorldManager_QueryStyleChip(int key)
{
    World *world = WorldManager_PrimaryWorld(&s_wm_targets);
    return (BindingValue){ .type = BIND_INT, .as.i = (world && world->style_id == key) ? 1 : 0 };
}
// The entry-rule chips' click payloads (slot i sets rule i).
static const WorldEntry s_wm_entries[WORLD_ENTRY_COUNT] = {WORLD_ENTRY_OPEN, WORLD_ENTRY_SAME_KIND, WORLD_ENTRY_CLOSED};
// Click an entry-rule chip: set that rule on every shown world (the selected worlds, or the context world when none is
// selected), as the render-style chips do. The root world is never in the list, so it stays open.
static void HandleEntryChipClick(UIElement *chip)
{
    const WorldEntry *entry = chip ? (const WorldEntry *)chip->interaction_user_data : NULL;
    if (!entry)
    {
        return;
    }
    EntityId world_ids[UNIVERSE_MAX_WORLDS];
    int count = WorldManager_CollectDeletableWorlds(&s_wm_targets, world_ids, UNIVERSE_MAX_WORLDS);
    for (int i = 0; i < count; i++)
    {
        World *world = Universe_GetWorldById(&G_Universe, world_ids[i]);
        if (world)
        {
            world->entry = *entry;
        }
    }
}
// Query for an entry-rule chip's highlight (the key is its rule): 1 while it is the shown world's rule, else 0.
static BindingValue WorldManager_QueryEntryChip(int key)
{
    World *world = WorldManager_PrimaryWorld(&s_wm_targets);
    return (BindingValue){ .type = BIND_INT, .as.i = (world && (int)world->entry == key) ? 1 : 0 };
}
// DELETE WORLD: enqueue deletes for the shown worlds by id (shared with the DELETE key). The selection is left alone; the delete command clears it as the DELETE key's does.
// An engine chip of the NEW view was clicked: the next world's kind becomes the chip's (its query key).
static void WorldManager_HandleNewKindClick(UIElement *chip)
{
    const WorldKind *kind = chip ? (const WorldKind *)chip->interaction_user_data : NULL;
    if (kind)
    {
        G_Universe.next_kind = *kind;
    }
}

// Whether the NEW view's 3D-only rows are currently shown (1 / 0), or -1 before the first sync.
static int s_wm_new_rows_3d_shown = -1;

// Show the NEW view's vector3 Spawn and Res (in place of the 2D ones) and Z scale rows only while the 3D engine chip is lit, and lock
// the single vector3 Gravity's x while the 2D chip is lit (the 2D engine has no x gravity)
// (the next world's kind is read every frame, so a scene load or any other change of next_kind is followed too). Only
// acts when the state flips.
static void WorldManager_SyncNewViewKind(void)
{
    int is_3d = (G_Universe.next_kind == WORLD_KIND_3D) ? 1 : 0;
    if (is_3d == s_wm_new_rows_3d_shown)
    {
        return;
    }
    s_wm_new_rows_3d_shown = is_3d;
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.rows_new_2d); i++)
    {
        SetEnabledState(s_wm_ui.rows_new_2d[i], is_3d == 0);
    }
    if (s_wm_ui.new_gravity_field)
    {
        s_wm_ui.new_gravity_field->data.textbox.readonly_components = is_3d ? 0 : (1u << 0); // Bit 0: x
    }
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.new_rows_3d); i++)
    {
        SetEnabledState(s_wm_ui.new_rows_3d[i], is_3d != 0);
    }
    UpdateUISpace(s_wm_panel->root, s_wm_panel->seed_box); // A shown or hidden row changes the layout
}

// The kinds the engine chips stand for (their click user data).
static const WorldKind s_wm_new_kinds[2] = {WORLD_KIND_2D, WORLD_KIND_3D};

// Query for an engine chip's highlight: 1 while `key` (a WorldKind) is the next world's kind.
static BindingValue WorldManager_QueryNewKind(int key)
{
    return (BindingValue){.type = BIND_INT, .as.i = ((int)G_Universe.next_kind == key) ? 1 : 0};
}

static void HandleDeleteWorldsClick(UIElement *button)
{
    (void)button;
    EntityId world_ids[UNIVERSE_MAX_WORLDS];
    int count = WorldManager_CollectDeletableWorlds(&s_wm_targets, world_ids, UNIVERSE_MAX_WORLDS);
    if (count > 0)
    {
        EnqueueDeleteWorlds(world_ids, count);
    }
}

// ============================================================================
// Element id-registration + wiring (post-load)
// ============================================================================

// Look up an element by id in the loaded tree, logging (and tolerating) a miss. Every use is
// null-guarded, so a missing id degrades to an inert field, not a crash.
static UIElement *WorldManager_Find(UIElement *root, const char *id)
{
    return PanelShared_Find(root, "WorldManager", id);
}

// Bind a NEW-view field to one of the next-world parameters (a fixed address, source and sink).
static void WorldManager_BindNewField(UIElement *root, const char *id, DataType type, void *address,
                                      int precision)
{
    UIElement *textbox = WorldManager_Find(root, id);
    if (textbox)
    {
        textbox->data.textbox.data_type = type; // Parse / format agrees with the bound data.
        BindTextboxStable(textbox, type, address, precision);
    }
}

// Fill the render-style chip slots (FLAGS view): one per world style id, INHERIT then every catalogue style by its
// label; the unused slots are hidden. Safe to call again when the catalogue changes (each chip's binding is replaced).
static void WorldManager_RegisterStyleChips(UIElement *root)
{
    int style_ids = PostFX_WorldStyleCount();
    for (int i = 0; i < WM_STYLE_CHIP_COUNT; i++)
    {
        char chip_id[16];
        snprintf(chip_id, sizeof chip_id, "wm_style_%d", i);
        UIElement *chip = WorldManager_Find(root, chip_id);
        s_wm_style_ids[i] = i;
        if (i < style_ids)
        {
            const char *label = (i == WORLD_STYLE_INHERIT) ? "INHERIT" : StyleCatalogue_Get(i - 1)->label;
            PanelShared_SetupBoundChip(chip, label, HandleStyleChipClick, &s_wm_style_ids[i],
                                       WorldManager_QueryStyleChip, i);
        }
        SetEnabledState(chip, i < style_ids);
    }
}

void WorldManager_RefreshStyleChips(void)
{
    if (s_wm_panel)
    {
        WorldManager_RegisterStyleChips(s_wm_panel->root);
        UpdateUISpace(s_wm_panel->root, s_wm_panel->seed_box); // A shown or hidden slot changes the layout
    }
}

// Re-acquire every UIElement* the layout and the C click handlers need, from the loaded tree, and
// wire the C-owned behaviour (flags, chips, buttons, NEW-view bindings, notes).
static void WorldManager_RegisterElements(UIElement *root)
{
    // --- Header (title / sub-line / tint box) and chips ---
    PanelShared_HeaderBind(&s_wm_ui.header, root, s_wm_panel->palette, "world_header", "wm_header_title", "wm_header_sub");
    s_wm_ui.kind_chips = WorldManager_Find(root, "kind_chips");
    static const char *chip_ids[2] = {"wm_kind_world", "wm_kind_cell"};
    for (int i = 0; i < 2; i++)
    {
        s_wm_ui.kind_chip[i] = WorldManager_Find(root, chip_ids[i]);
        if (s_wm_ui.kind_chip[i])
        {
            s_wm_ui.kind_chip[i]->on_click = HandleKindChipClick;
            s_wm_ui.kind_chip[i]->interaction_user_data = (void *)&s_wm_chip_kinds[i];
        }
    }
    s_wm_ui.tab_container = WorldManager_Find(root, "world_manager_views");

    // --- "values: primary only" notes (a Textbox value= attribute would be parsed as a number) ---
    static const char *note_ids[3] = {"wm_note_props", "wm_note_grid", "wm_note_cell"};
    for (int i = 0; i < 3; i++)
    {
        s_wm_ui.note[i] = WorldManager_Find(root, note_ids[i]);
        PanelShared_SetNoteText(s_wm_ui.note[i]);
    }

    // --- Lockable editable fields. Their bindings (query + write) come from the markup; floats
    //     need a display precision of 2 as the old panel used. ---
    static const char *world_field_ids[8] = {"wm_restitution", "wm_friction", "wm_basis_u",  "wm_basis_v",
                                             "wm_origin3",     "wm_scale_z",  "wm_gravity3", "wm_res3"};
    for (int i = 0; i < 8; i++)
    {
        s_wm_ui.world_fields[i] = WorldManager_Find(root, world_field_ids[i]);
        if (i < 2 || i == 5) // The float fields (the two bases and the vector3 origin / gravity are vectors)
        {
            PanelShared_SetPrecision(s_wm_ui.world_fields[i], 2);
        }
    }
    // --- The vector3 Origin's x, y are the placement in the parent, set by dragging, so they are drawn read-only (the
    //     write callback ignores them too); only z is editable. Component bits: 0 x, 1 y. ---
    if (s_wm_ui.world_fields[4])
    {
        s_wm_ui.world_fields[4]->data.textbox.readonly_components = (1u << 0) | (1u << 1);
    }
    // --- Likewise the vector3 Res: columns and rows follow the painted grid; only z, the layers, is editable. ---
    if (s_wm_ui.world_fields[7])
    {
        s_wm_ui.world_fields[7]->data.textbox.readonly_components = (1u << 0) | (1u << 1);
    }
    // --- 3D-only rows: a TextField's id is its textbox, whose parent is the row (label + textbox). Shown by
    //     ApplyLayout for a 3D world only (the vector2 Origin row is its 2D counterpart, hidden then). The Z scale
    //     note is its own element. ---
    static const char *const rows_2d_ids[2] = {"wm_origin", "wm_grid_res"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *field = WorldManager_Find(root, rows_2d_ids[i]);
        s_wm_ui.rows_2d[i] = field ? field->parent : NULL;
    }
    s_wm_ui.rows_3d[0] = s_wm_ui.world_fields[4] ? s_wm_ui.world_fields[4]->parent : NULL;
    s_wm_ui.rows_3d[1] = s_wm_ui.world_fields[5] ? s_wm_ui.world_fields[5]->parent : NULL;
    s_wm_ui.rows_3d[3] = s_wm_ui.world_fields[7] ? s_wm_ui.world_fields[7]->parent : NULL;
    s_wm_ui.rows_3d[2] = WorldManager_Find(root, "wm_note_zscale");
    if (s_wm_ui.rows_3d[2])
    {
        // A z scale other than 1 stops the world sharing the sun shadow map (SunShadow_PlacementShares). Kept short
        // enough for one line of the panel's width (a longer note is clipped).
        snprintf(s_wm_ui.rows_3d[2]->data.textbox.text.string, sizeof(s_wm_ui.rows_3d[2]->data.textbox.text.string),
                 "Not 1.0: no sun shadows");
    }

    // --- COMP view: each world component's card and Available row, and the shared cards bound to the shown world ---
    char comp_id[32];
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_comp_sections); i++)
    {
        WMComponentSection *section = &s_wm_comp_sections[i];
        snprintf(comp_id, sizeof comp_id, "wm_sec_%s", section->key);
        section->attached = WorldManager_Find(root, comp_id);
        snprintf(comp_id, sizeof comp_id, "wm_avail_%s", section->key);
        section->available = WorldManager_Find(root, comp_id);
        static const char *const s_button_prefixes[2] = {"wm_btn_", "wm_avail_btn_"};
        for (int b = 0; b < 2; b++)
        {
            snprintf(comp_id, sizeof comp_id, "%s%s", s_button_prefixes[b], section->key);
            UIElement *button = WorldManager_Find(root, comp_id);
            if (button)
            {
                button->on_click = HandleWorldComponentClick;
                button->interaction_user_data = section;
            }
        }
    }
    // LOOK labels: the id finds the row's textbox; its row's first child is the label cell.
    static const char *const s_look_ids[2] = {"wm_look_fill", "wm_look_line"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *look_box = WorldManager_Find(root, s_look_ids[i]);
        s_wm_look_labels[i] = (look_box && look_box->parent) ? look_box->parent->first_child : NULL;
    }
    s_wm_comp_attached_empty = WorldManager_Find(root, "wm_comp_attached_empty");
    s_wm_comp_avail_empty = WorldManager_Find(root, "wm_comp_avail_empty");
    int card_owner = ComponentCards_AddTarget(WorldManager_CardTarget);
    ComponentCards_BindSun(root, "WorldManager", "wm_sun_", card_owner, s_wm_sun_fields);
    ComponentCards_BindAmbience(root, "WorldManager", "wm_ambience_", card_owner, s_wm_ambience_fields);

    s_wm_ui.cell_fields[0] = WorldManager_Find(root, "wm_cell_warp_u");
    s_wm_ui.cell_fields[1] = WorldManager_Find(root, "wm_cell_warp_v");
    // The rows (a field's parent) and flag buttons that only the 2D engine uses, hidden for cells of a 3D world.
    static const char *const cell_row_ids[4] = {"wm_cell_value", "wm_cell_fill", "wm_cell_warp_u", "wm_cell_warp_v"};
    for (int i = 0; i < 4; i++)
    {
        UIElement *field = WorldManager_Find(root, cell_row_ids[i]);
        s_wm_ui.cell_rows_2d[i] = field ? field->parent : NULL;
    }
    s_wm_ui.cell_flags_2d[0] = WorldManager_Find(root, "wm_cell_walkable");
    s_wm_ui.cell_flags_2d[1] = WorldManager_Find(root, "wm_cell_hazard");
    s_wm_ui.cell_flags_2d[2] = WorldManager_Find(root, "wm_cell_spawn");
    PanelShared_SetPrecision(WorldManager_Find(root, "wm_cell_value"), 1);
    PanelShared_SetPrecision(WorldManager_Find(root, "wm_cell_fill"), 1);

    // --- Flag buttons: acquire + wire handler + user_data + query SOURCE per family ---
    PanelShared_WireFlags(root, s_wm_world_flags, ARRAY_COUNT(s_wm_world_flags), FLAG_FAMILY_WORLD);
    PanelShared_WireFlags(root, s_wm_cell_flags, ARRAY_COUNT(s_wm_cell_flags), FLAG_FAMILY_CELL);

    // --- Render-style chips (FLAGS view) ---
    WorldManager_RegisterStyleChips(root);
    // --- Entry-rule chips (FLAGS view): one per rule, each lit while it is the shown world's rule ---
    for (int i = 0; i < WORLD_ENTRY_COUNT; i++)
    {
        char chip_id[16];
        snprintf(chip_id, sizeof chip_id, "wm_entry_%d", i);
        PanelShared_SetupBoundChip(WorldManager_Find(root, chip_id), WorldEntry_Label((WorldEntry)i),
                                   HandleEntryChipClick, (void *)&s_wm_entries[i], WorldManager_QueryEntryChip, i);
    }

    // --- DELETE WORLD and NEW WORLD ---
    s_wm_ui.delete_button = WorldManager_Find(root, "wm_delete_world");
    if (s_wm_ui.delete_button)
    {
        s_wm_ui.delete_button->on_click = HandleDeleteWorldsClick;
    }
    UIElement *new_world = WorldManager_Find(root, "wm_new_world");
    if (new_world)
    {
        new_world->on_click = HandleBtnSubmitClick;
        new_world->interaction_user_data = &s_wm_action_create_world;
    }

    // --- NEW view: the engine chips (2D / 3D), each lit while it is the next world's kind ---
    PanelShared_SetupBoundChip(WorldManager_Find(root, "wm_new_kind_2d"), "2D", WorldManager_HandleNewKindClick,
                               (void *)&s_wm_new_kinds[0], WorldManager_QueryNewKind, WORLD_KIND_2D);
    PanelShared_SetupBoundChip(WorldManager_Find(root, "wm_new_kind_3d"), "3D", WorldManager_HandleNewKindClick,
                               (void *)&s_wm_new_kinds[1], WorldManager_QueryNewKind, WORLD_KIND_3D);

    // --- NEW view: bind the next-world parameters once (fixed addresses; the 3D Spawn is bound from the markup) ---
    WorldManager_BindNewField(root, "wm_new_spawn", VECTOR2D, GetNextWorldSpawnOriginPtr(), 0);
    WorldManager_BindNewField(root, "wm_new_res", VECTOR2D, GetNextWorldResolutionPtr(), 0);
    WorldManager_BindNewField(root, "wm_new_objects", INT, GetNextWorldBodyCountPtr(), 0);

    WorldManager_BindNewField(root, "wm_new_basis_u", VECTOR2D, GetNextWorldBasisUPtr(), 0);
    WorldManager_BindNewField(root, "wm_new_basis_v", VECTOR2D, GetNextWorldBasisVPtr(), 0);
    // The 3D-only parameters (the vector3 Spawn and the Z scale); their rows follow the engine chip
    // (WorldManager_SyncNewViewKind), the vector3 Spawn replacing the vector2 one while the 3D chip is lit.
    WorldManager_BindNewField(root, "wm_new_scale_z", FLOAT, GetNextWorldScaleZPtr(), 2);
    // The one vector3 Gravity serves both chips (its binding switches with next_kind); only its x lock follows the chip.
    s_wm_ui.new_gravity_field = WorldManager_Find(root, "wm_new_gravity3");
    static const char *const new_rows_2d_ids[2] = {"wm_new_spawn", "wm_new_res"};
    static const char *const new_rows_3d_ids[3] = {"wm_new_spawn3", "wm_new_scale_z", "wm_new_res3"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *field = WorldManager_Find(root, new_rows_2d_ids[i]);
        s_wm_ui.rows_new_2d[i] = field ? field->parent : NULL;
    }
    for (int i = 0; i < 3; i++)
    {
        UIElement *field = WorldManager_Find(root, new_rows_3d_ids[i]);
        s_wm_ui.new_rows_3d[i] = field ? field->parent : NULL;
    }

    s_wm_new_rows_3d_shown = -1; // Unknown: the next draw applies the chip's state
}

// ============================================================================
// Selection-driven layout
// ============================================================================

// Selector callback. Runs for user tab clicks (and the layout's own SelectView, which restores the
// remembered tab afterwards): records the tab and keeps the shown-view code in step.
static void WorldManager_OnViewSelected(View *view)
{
    ViewHostSystem_HandleViewSelected(view);
    if (s_wm_selector)
    {
        s_wm_tab = (int)s_wm_selector->active_index;
        s_wm_shown_view = s_wm_tab;
    }
}

// Apply everything the targets decide: header tint, kind chips, tab row and shown view, the field
// locks and notes, and the DELETE WORLD label. Called when the layout signature changes.
static void WorldManager_ApplyLayout(const WMTargets *targets, int deletable)
{
    if (!s_wm_panel || !s_wm_selector || s_wm_selector->count <= WM_VIEW_NEW)
    {
        return;
    }

    bool multi = targets->count > 1;
    bool world_kind = (targets->kind == TARGET_KIND_WORLD);

    // Header tint: amber while several targets are edited together.
    PanelShared_HeaderSetTint(&s_wm_ui.header, multi);

    // Kind chips: only when the selection holds both worlds and cells; the shown kind is the active chip.
    bool chips = targets->world_count > 0 && targets->cell_count > 0;
    if (s_wm_ui.kind_chips)
    {
        SetEnabledState(s_wm_ui.kind_chips, chips);
    }
    static const char *chip_names[2] = { "WORLDS", "CELLS" };
    for (int i = 0; i < 2; i++)
    {
        UIElement *chip = s_wm_ui.kind_chip[i];
        if (!chip)
        {
            continue;
        }
        char label[32];
        snprintf(label, sizeof(label), "%s %d", chip_names[i],
                 i == 0 ? targets->world_count : targets->cell_count);
        PanelShared_SetButtonText(chip, label);

        // Chips share the tab / toggle two-state roles: ACTIVE (amber + ink) or INACTIVE (teal + cream).
        UIElement_ApplyRoleColours(chip, s_wm_panel->palette,
                                   s_wm_chip_kinds[i] == targets->kind ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE);
    }

    // Tab row: world kinds only; FLAGS is hidden for the root world (it has no editable flags).
    if (s_wm_ui.tab_container)
    {
        SetEnabledState(s_wm_ui.tab_container, world_kind);
    }
    SetEnabledState(s_wm_selector->buttons[WM_VIEW_FLAGS], !targets->is_root);

    // Shown view: the CELL view for cells, otherwise the remembered tab (PROPS while FLAGS is hidden).
    int desired = WM_VIEW_CELL;
    if (world_kind)
    {
        desired = s_wm_tab;
        if (desired == WM_VIEW_FLAGS && targets->is_root)
        {
            desired = WM_VIEW_PROPS;
        }
    }
    if (desired != s_wm_shown_view)
    {
        if (desired == WM_VIEW_CELL)
        {
            PanelShared_ShowOnlyView(s_wm_panel, desired);
        }
        else
        {
            PanelShared_SelectViewKeepingTab(s_wm_selector, (size_t)desired, &s_wm_tab);
        }
        s_wm_shown_view = desired;
    }

    // LOOK: the root world's colours are the scene background and the universe grid line, so they are named so.
    static const char *const s_look_names[2][2] = {{"Fill", "Line"}, {"Background", "Grid"}};
    for (int i = 0; i < 2; i++)
    {
        if (s_wm_look_labels[i])
        {
            safe_strncpy(s_wm_look_labels[i]->data.label.text.string, s_look_names[targets->is_root ? 1 : 0][i],
                         MAX_LABEL_CHARS);
        }
    }

    // 3D-only rows (the vector3 Origin and Res, Z scale and its note) show for a 3D world, where the vector2 Origin and
    // text Res rows are hidden. The vector3 Gravity row shows for both engines; a 2D world has no x gravity, so its x is
    // drawn read-only.
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.rows_2d); i++)
    {
        SetEnabledState(s_wm_ui.rows_2d[i], !targets->is_3d);
    }
    if (s_wm_ui.world_fields[6])
    {
        s_wm_ui.world_fields[6]->data.textbox.readonly_components = targets->is_3d ? 0 : (1u << 0); // Bit 0: x
    }
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.rows_3d); i++)
    {
        SetEnabledState(s_wm_ui.rows_3d[i], targets->is_3d);
    }
    // Cells of a 3D world: hide the fields and flags only the 2D engine uses (value, fill, warp, walkable, hazard, spawn).
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.cell_rows_2d); i++)
    {
        SetEnabledState(s_wm_ui.cell_rows_2d[i], !targets->cells_3d);
    }
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_ui.cell_flags_2d); i++)
    {
        SetEnabledState(s_wm_ui.cell_flags_2d[i], !targets->cells_3d);
    }
    UpdateUISpace(s_wm_panel->root, s_wm_panel->seed_box); // A shown or hidden row changes the layout

    // Value fields are read-only in multi-select (and for the root world); the notes say so.
    PanelShared_SetFieldsLocked(s_wm_ui.world_fields, ARRAY_COUNT(s_wm_ui.world_fields),
                                &s_wm_world_fields_locked, multi || targets->is_root);
    PanelShared_SetFieldsLocked(s_wm_ui.cell_fields, ARRAY_COUNT(s_wm_ui.cell_fields),
                                &s_wm_cell_fields_locked, multi);
    for (int i = 0; i < 3; i++)
    {
        if (s_wm_ui.note[i])
        {
            SetEnabledState(s_wm_ui.note[i], multi);
        }
    }

    // DELETE WORLD: says what it deletes; hidden for cells, the root world alone, or nothing deletable.
    if (s_wm_ui.delete_button)
    {
        char label[32];
        if (deletable > 1)
        {
            snprintf(label, sizeof(label), "DELETE %d WORLDS", deletable);
        }
        else
        {
            snprintf(label, sizeof(label), "DELETE WORLD");
        }
        PanelShared_SetButtonText(s_wm_ui.delete_button, label);
        SetEnabledState(s_wm_ui.delete_button, deletable > 0);
    }
}

// ============================================================================
// Module Lifecycle
// ============================================================================

// Build the World Manager: load world_manager.xml, build its host on the right-panel viewport through
// the shared panel builder, re-acquire every element by id and wire the C-owned behaviour, then lay
// the panel out over the valid viewport space.
void InitWorldManagerSystem(void)
{
    // Tab state is reset first: the selection callback fires while the builder shows the initial view.
    s_wm_tab = WM_VIEW_PROPS;
    s_wm_shown_view = WM_SHOWN_UNKNOWN;

    const PanelMarkupDesc desc = {
        .file = UI_COMPONENTS_DIR "/world_manager.xml",
        .viewport = &rpanel_viewport,
        .host_padding = {5.0f, 5.0f},
        .resolve_binding = WorldManager_ResolveBinding,
        .resolve_command = WorldManager_ResolveCommand,
        .resolve_view_type = WorldManager_ResolveViewType,
        .on_view_selected = WorldManager_OnViewSelected,   // records the chosen tab
    };
    UIElement *root = NULL;
    s_wm_panel = PanelShared_BuildFromMarkup(&desc, &s_wm_selector, &root);
    if (!s_wm_panel)
    {
        return;
    }

    // ID-REGISTRATION + WIRING PASS, then the first layout over the valid viewport space.
    WorldManager_RegisterElements(root);
    UpdateUISpace(s_wm_panel->root, s_wm_panel->seed_box);
}
void DrawWorldManagerSystem(void)
{
    if (!s_wm_panel || !s_wm_panel->root)
    {
        return;
    }

    // Resolve what the panel shows once, so every binding query this frame agrees.
    WorldManager_ResolveTargets(&s_wm_targets);

    // Re-apply the layout only when one of its inputs changes.
    int deletable_indices[UNIVERSE_MAX_WORLDS];
    WMLayoutSignature signature;
    memset(&signature, 0, sizeof(signature)); // Zero the padding too, so the memcmp below is exact.
    signature.kind = s_wm_targets.kind;
    signature.count = s_wm_targets.count;
    signature.world_count = s_wm_targets.world_count;
    signature.cell_count = s_wm_targets.cell_count;
    signature.deletable = WorldManager_CollectDeletableWorlds(&s_wm_targets, deletable_indices, UNIVERSE_MAX_WORLDS);
    signature.is_root = s_wm_targets.is_root;
    signature.is_3d = s_wm_targets.is_3d;
    signature.cells_3d = s_wm_targets.cells_3d;
    if (!s_wm_signature_valid || memcmp(&signature, &s_wm_signature, sizeof(signature)) != 0)
    {
        s_wm_signature = signature;
        s_wm_signature_valid = true;
        WorldManager_ApplyLayout(&s_wm_targets, signature.deletable);
    }

    WorldManager_SyncNewViewKind();

    // The COMP view's Attached/Available split follows the primary world's components every draw.
    WorldManager_RefreshComponents();
    ViewHostSystem_Draw(s_wm_panel);
}

Frame2d *GetWorldManagerSpaceFrame(void)
{
    return ViewHostSystem_GetSpaceFrame(s_wm_panel);
}

bool SetWorldManagerSpaceBasis(Vector2d basis_u, Vector2d basis_v)
{
    return ViewHostSystem_SetSpaceBasis(s_wm_panel, basis_u, basis_v);
}

void ResetWorldManagerSpaceBasis(void)
{
    ViewHostSystem_ResetSpaceBasis(s_wm_panel);
}

UIElement *GetWorldManagerRoot(void)
{
    return s_wm_panel ? s_wm_panel->root : NULL;
}

// Destroy the World Manager and clear its cached UI references and panel-local state.
void DestroyWorldManagerSystem(void)
{
    ViewHostSystem *panel = s_wm_panel;
    s_wm_panel = NULL;
    ViewHostSystem_Destroy(panel);

    PanelShared_ResetFlagButtons(s_wm_world_flags, ARRAY_COUNT(s_wm_world_flags));
    PanelShared_ResetFlagButtons(s_wm_cell_flags, ARRAY_COUNT(s_wm_cell_flags));
    memset(&s_wm_ui, 0, sizeof(s_wm_ui));
    memset(&s_wm_targets, 0, sizeof(s_wm_targets));
    // The COMP view's element pointers die with the panel.
    for (size_t i = 0; i < ARRAY_COUNT(s_wm_comp_sections); i++)
    {
        s_wm_comp_sections[i].attached = NULL;
        s_wm_comp_sections[i].available = NULL;
    }
    s_wm_comp_attached_empty = NULL;
    s_wm_comp_avail_empty = NULL;
    s_wm_look_labels[0] = NULL;
    s_wm_look_labels[1] = NULL;
    memset(s_wm_sun_fields, 0, sizeof(s_wm_sun_fields));
    memset(s_wm_ambience_fields, 0, sizeof(s_wm_ambience_fields));
    s_wm_selector = NULL; // Freed by ViewHostSystem_Destroy with the panel.
    s_wm_tab = WM_VIEW_PROPS;
    s_wm_shown_view = WM_SHOWN_UNKNOWN;
    s_wm_world_fields_locked = false;
    s_wm_cell_fields_locked = false;
    s_wm_chip_kind = TARGET_KIND_NONE;
    s_wm_signature_valid = false;
}
