/**********************************************************************************************
 *
 *   raylib - Advance Game template
 *
 **********************************************************************************************/
#include "raylib.h"
#include <stdint.h>
#include "math/cvectors2d.h"
#include "common/common.h"
#include "camera/camera.h"
#include "ui/ui.h"
#include "ui/ui_renderer.h"
#include "ui/ui_input.h"
#include "system/ui_system.h"
#include "system/ui/world_manager_system.h"
#include "system/ui/state_manager_system.h"
#include "system/view_host_system.h"
#include "system/ui/utility_panel_system.h"
#include "system/ui/visual_panel_system.h"
#include "entities/entity_factory.h"
#include "system/ui/popup_menu.h"
#include "system/ui/dropdown.h"
#include "system/ui/tool_options.h"
#include "editor/transform_gizmo.h" // TransformGizmo_IsDragging (a right click then cancels the drag, not the menu)
#include "system/ui/confirm_dialog.h"
#include "system/ui/info_strip_system.h"
#include "system/ui/toolbar_system.h"
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/universe.h"
#include "input/drag_interaction.h"
#include "system/systems.h"
#include "system/utility_system.h"
#include "system/viewport_system.h"
#include "system/debug_overlay_system.h"
#include "memory/cmemory.h"
#include "system/ui/ui_loader.h"
#include "world/target_resolver.h"
#include "entities/entity_registry.h"
#include "entities/entity_catalogue.h"
#include "system/ui/detail_strip_system.h"
#include "system/frame_profiler.h" // PROFILE_BEGIN / PROFILE_END (the UI draw phase)

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------
UIState G_UIState = {0};
bool ui_borders_enabled = false;

// Currently active tool for the vertical tool toolbar. Radio-exclusive: at most one tool is
// active at a time, defaulting to TOOL_NONE (no additive tool action runs).
static ActiveTool g_active_tool = TOOL_NONE;

// Active tile type for the cell-paint tool. Module-owned like g_active_tool: a single small
// integer the paint-commit reads to stamp painted cells and the cycle toolbar button advances.
// Defaults to 1 (the first non-default, visibly-coloured palette type) so a fresh paint click
// produces an immediately visible colour change rather than repainting with the grid's own fill
// (tile_type 0 renders as the grid colour, i.e. identical to an unpainted cell). The value is
// always kept within the palette range by UIState_SetActiveTileType.
static int g_active_tile_type = 1;

// Active prefab for the spawn tool. Module-owned exactly like g_active_tile_type: a single small
// index the spawn commit reads (to pick the catalogue entry) and the cycle toolbar button advances.
// Defaults to 0 (the first catalogue entry). Always kept within the catalogue range by
// UIState_SetActivePrefab; when the catalogue is empty it stays 0 and spawning is a no-op.
static int g_active_prefab = 0;

// Independent on/off state for the in-world geometry (vertex) editor. NOT part of the
// radio-exclusive tool set: toggling it never changes g_active_tool, and it is not a debug
// overlay. GeometryEditor_IsEnabled reads it (together with a non-NULL selection) as the single
// gate for vertex-handle input and rendering. Defaults OFF.
static bool g_geometry_edit_active = false;
// ------------------TOTAL SCREEN-------------------------
// Logical->pixel-space conversion properties

// Default UI Properties
// All UI layout values below are in UI pixels (drawn at the integer UI pixel scale).
const Vector2d ui_standard_container_padding = {3.0f, 3.0f};
// Field rows and titles start exactly at the content edge of their section.
const Vector2d ui_standard_field_padding = {0.0f, 0.0f};
// Section padding: 6 px, measured from the box's outer edge (the 1 px border
// is drawn inside the box, so content sits 6 px from the outer edge as in the mock).
const Vector2d ui_section_padding = {6.0f, 6.0f};
// ViewHost / View padding on top of the 5 px root padding: 5 + 1 = 6 px panel inset.
const Vector2d ui_host_padding = {1.0f, 1.0f};
// Root padding of the single-row read-only strips (info, detail): the 5 px panel root inset on the
// x axis only, so the fields clear the band's left and right edges without eating into the band's
// 25 px row height.
const Vector2d ui_strip_host_padding = {5.0f, 0.0f};
const Vector2d ui_standard_button_padding = {1.0f, 1.0f};
// Horizontal padding each side of a tab or tab-like option. Tabs hug their text, so width = text +
// 2 * this (rule R-1). Wider than the 1 px button padding, which would leave tab text touching its edges.
const Vector2d ui_standard_tab_padding = {3.0f, 1.0f};
// Text-field rows (and Textbox/Label defaults) fill their parent's width; height stays 25 px.
const Size ui_standard_control_size = {{233.0f, 25.0f}, AXIS_FILL, AXIS_FIXED};
// The input FILLS the row after the label column (the label is a fixed-width column).
const Size ui_standard_textfield_input_size = {{1.0f, 1.0f}, AXIS_FILL, AXIS_PERCENT};
// First-frame / fallback label column width: 118 px ("Restitution" run + 2 px).
const float ui_standard_textfield_label_width = 118.0f;
// Buttons span the full inner width of their container; height is 25 px.
const Size ui_standard_button_size = {{161.0f, 25.0f}, AXIS_FILL, AXIS_FIXED};
// Icon-only tool and toggle buttons (toolbar): 34 px wide, one standard 25 px control high.
const Size ui_standard_icon_button_size = {{UI_ICON_BUTTON_WIDTH_PX, UI_CONTROL_HEIGHT_PX}, AXIS_FIXED, AXIS_FIXED};
// Shared size for container title labels: width HUGS the title's measured text (uncapped,
// dimensions.x == 0) so the title can never be clipped; the height is one 16 px FONT_LARGE row
// so, with 6 px padding and a 3 px gap, the first control lands 25 px below the box top.
const Size ui_title_size = {{0.0f, 16.0f}, AXIS_HUG, AXIS_FIXED};
const Size ui_standard_container_size = {{1, 0.5}, AXIS_PERCENT, AXIS_PERCENT};
const Size ui_fill_container_size = {{1.0f, 1.0f}, AXIS_FILL, AXIS_FILL};
const Size ui_standard_selector_container_size = UI_SIZE_HUG;
const Size ui_standard_selector_button_size = {{88.0f, 25.0f}, AXIS_FIXED, AXIS_FIXED};
// NOTE: the middle field of each Layout literal is NumberForm (NONE), NOT an AxisSizeMode.
const Layout ui_standard_stack_spacing = {{0.0f, 3.0f}, NONE, FLOW_STACKED};
// 6 px between a panel's top-level blocks (header, tab row, sections).
const Layout ui_view_stack_spacing = {{0.0f, 6.0f}, NONE, FLOW_STACKED};
const Layout ui_standard_stack_wrap_spacing = {{3.0f, 3.0f}, NONE, FLOW_STACKED_WRAP};
const Layout ui_standard_inline_wrap_spacing = {{3.0f, 3.0f}, NONE, FLOW_INLINE_WRAP};
const Layout ui_standard_inline_spacing = {{3.0f, 0.0f}, NONE, FLOW_INLINE};
const Layout ui_zero_inline_spacing = {{0.0f, 0.0f}, NONE, FLOW_INLINE};

static UIStateSelectionChangedCallback ui_selection_changed_callback = NULL;
static void *ui_selection_changed_user_data = NULL;
// UI Elements

//----------------------------------------------------------------------------------
// Gameplay Screen Functions Definition
//----------------------------------------------------------------------------------


//----------------------------------------------------------------------------------
// Central SelectionSet (mixed entity/world/cell TargetRef membership)
//----------------------------------------------------------------------------------

// Lazily create the backing LArray on first use. G_UIState is a {0} global with no explicit
// teardown and InitUI may re-run on screen transitions, so a {0} array (elem_bytes == 0) must
// never be pushed to; this guards that without per-frame allocation.
static void SelectionSet_EnsureInit(void)
{
    if (G_UIState.selection_set.elem_bytes == 0)
    {
        // A small initial capacity covers the common 1-3 member case without churn.
        G_UIState.selection_set = MakeLArray(4, sizeof(TargetRef));
    }
}

// Identity for "same member": entities match by id, worlds by index, cells by owning world and
// cell index. A TARGET_KIND_NONE ref never equals anything (including another NONE).
static bool SelectionSet_RefsEqual(TargetRef a, TargetRef b)
{
    if (a.kind != b.kind || a.kind == TARGET_KIND_NONE)
    {
        return false;
    }

    switch (a.kind)
    {
        case TARGET_KIND_ENTITY:
            return a.as.entity == b.as.entity;
        case TARGET_KIND_WORLD:
            return a.as.world_id == b.as.world_id;
        case TARGET_KIND_CELL:
            return a.as.cell.world_id == b.as.cell.world_id &&
                   a.as.cell.lattice_x == b.as.cell.lattice_x &&
                   a.as.cell.lattice_y == b.as.cell.lattice_y;
        default:
            return false;
    }
}

// Empty the selection set, retaining its allocated capacity for reuse.
void SelectionSet_Clear(void)
{
    SelectionSet_EnsureInit();
    ClearLArray(&G_UIState.selection_set);
}

// Report whether an equal ref is already a member of the set.
bool SelectionSet_Contains(TargetRef ref)
{
    SelectionSet_EnsureInit();
    TargetRef *member = NULL;
    LArray_ForEach(&G_UIState.selection_set, TargetRef*, member)
    {
        if (SelectionSet_RefsEqual(*member, ref))
        {
            return true;
        }
    }
    return false;
}

// Return the number of members currently in the set.
int SelectionSet_Count(void)
{
    SelectionSet_EnsureInit();
    return LArray_Count(&G_UIState.selection_set);
}

// Add a member to the set. TARGET_KIND_NONE is ignored so a failed pick never adds junk; an
// already-present ref is a no-op so the collection stays a true set.
void SelectionSet_Add(TargetRef ref)
{
    SelectionSet_EnsureInit();
    if (ref.kind == TARGET_KIND_NONE || SelectionSet_Contains(ref))
    {
        return;
    }
    // On allocation failure LArray_Push leaves the set unchanged; the add simply does not take
    // effect this frame, which is recoverable (no partial state to unwind).
    LArray_Push(&G_UIState.selection_set, &ref);
}

// Remove an equal member if present. Uses order-preserving removal (not swap-pop) so removing a
// non-primary member does not silently promote an arbitrary element to primary. Returns whether
// a member was removed.
bool SelectionSet_Remove(TargetRef ref)
{
    SelectionSet_EnsureInit();
    for (int index = 0; index < G_UIState.selection_set.count; index++)
    {
        TargetRef *member = (TargetRef *)LArray_Get(&G_UIState.selection_set, index);
        if (member && SelectionSet_RefsEqual(*member, ref))
        {
            return LArray_RemoveAt(&G_UIState.selection_set, index);
        }
    }
    return false;
}

// Toggle a member: remove it if present, otherwise add it.
void SelectionSet_Toggle(TargetRef ref)
{
    if (SelectionSet_Contains(ref))
    {
        SelectionSet_Remove(ref);
    }
    else
    {
        SelectionSet_Add(ref);
    }
}

// Copy the member at `index` into *out. Returns false when out of range. Does not allocate, so it
// is safe to call per member in a loop.
bool SelectionSet_Get(int index, TargetRef *out)
{
    SelectionSet_EnsureInit();
    if (!out || index < 0 || index >= G_UIState.selection_set.count)
    {
        return false;
    }
    TargetRef *member = (TargetRef *)LArray_Get(&G_UIState.selection_set, index);
    if (!member)
    {
        return false;
    }
    *out = *member;
    return true;
}

// Return the primary (last-added) member, or a TARGET_KIND_NONE ref when the set is empty.
TargetRef SelectionSet_Primary(void)
{
    SelectionSet_EnsureInit();
    int count = G_UIState.selection_set.count;
    if (count <= 0)
    {
        return (TargetRef){ .kind = TARGET_KIND_NONE };
    }
    TargetRef *primary = (TargetRef *)LArray_Get(&G_UIState.selection_set, count - 1);
    return primary ? *primary : (TargetRef){ .kind = TARGET_KIND_NONE };
}

void UIState_SetSelectedBody2d(Body2d *object)
{
    // Centralise object selection writes so other systems stop mutating the UI state directly.
    UIState_SetSelection(object, G_UIState.selected_cell, G_UIState.selected_cell_index);
}

void UIState_SetSelectedEntityById(EntityId entity_id)
{
    // Resolve by stable ID at write time to avoid leaking cross-module pointer lookup details.
    if (entity_id == INVALID_ENTITY_ID)
    {
        UIState_SetSelectedBody2d(NULL);
        return;
    }

    Body2d *selected_body = Universe_GetBody2d(&G_Universe, entity_id, NULL);
    if (!selected_body && Universe_FindEntity(&G_Universe, entity_id, NULL))
    {
        // A 3D body has no Body2d to hand to UIState_SetSelection: replace the set with its id directly (the
        // same single-select result) and derive the primary fields from it.
        SelectionSet_Clear();
        SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = entity_id });
        UIState_SyncPrimaryFieldsFromSet();
        return;
    }
    UIState_SetSelectedBody2d(selected_body);
}

void UIState_SetSelection(Body2d *object, Cell *cell, int cell_index)
{
    // Keep object and cell selection updates in one write path to avoid partial state updates.
    EntityId prev_selected_entity_id = G_UIState.selected_entity_id;
    Body2d *prev_selected_body = G_UIState.selected_body;
    Cell *prev_selected_cell = G_UIState.selected_cell;
    int prev_selected_cell_index = G_UIState.selected_cell_index;

    G_UIState.selected_entity_id = object ? object->id : INVALID_ENTITY_ID;
    G_UIState.selected_body = object;
    G_UIState.selected_cell = cell;
    G_UIState.selected_cell_index = cell_index;

    // Capture the context world BEFORE the clear below: it is derived from the set's primary, so an
    // emptied set would always report ROOT.
    EntityId ref_world_id = UIState_GetContextWorldId();

    // Mirror a single-selection replace into the central set: clear it, then add the one member
    // this write represents (entity, else cell, else nothing). This makes every existing
    // single-select caller (which funnels through here) transparently drive the set.
    SelectionSet_Clear();
    if (object)
    {
        SelectionSet_Add((TargetRef){ .kind = TARGET_KIND_ENTITY, .as.entity = object->id });
    }
    else if (cell_index >= 0)
    {
        // A cell-only selection records a CELL ref for the context world captured above,
        // matching the info strip's existing owning-world resolution.
        World *ref_world = Universe_GetWorldById(&G_Universe, ref_world_id);
        // Convert the caller's dense index to an ABSOLUTE lattice coordinate (grid_origin + column/row),
        // because a dense index goes stale when the world grows but a lattice coordinate does not.
        if (ref_world && ref_world->grid_space.space.columns > 0 &&
            cell_index < ref_world->grid_space.space.cells.count)
        {
            const Space2d *ref_space = &ref_world->grid_space.space;
            SelectionSet_Add((TargetRef){
                .kind = TARGET_KIND_CELL,
                .as.cell = {
                    .world_id = ref_world_id,
                    .lattice_x = (int)ref_space->grid_origin.x + (cell_index % ref_space->columns),
                    .lattice_y = (int)ref_space->grid_origin.y + (cell_index / ref_space->columns),
                },
            });
        }
    }
    // A full clear (object == NULL, cell_index < 0) leaves the set empty.

    bool selection_changed = prev_selected_entity_id != G_UIState.selected_entity_id ||
                            prev_selected_body != G_UIState.selected_body ||
                            prev_selected_cell != G_UIState.selected_cell ||
                            prev_selected_cell_index != G_UIState.selected_cell_index;
    if (selection_changed && ui_selection_changed_callback)
    {
        ui_selection_changed_callback(G_UIState.selected_entity_id,
                                      G_UIState.selected_body,
                                      G_UIState.selected_cell,
                                      G_UIState.selected_cell_index,
                                      ui_selection_changed_user_data);
    }
}

// Derive the context world id from the SelectionSet primary (no stored copy): a world primary is
// that world, an entity primary is its owning world, a cell primary is the cell's world. An empty
// set, or a primary that no longer resolves to a live world, yields the root world's id.
EntityId UIState_GetContextWorldId(void)
{
    TargetRef primary = SelectionSet_Primary();
    EntityId world_id = INVALID_ENTITY_ID;

    switch (primary.kind)
    {
        case TARGET_KIND_WORLD:
            world_id = primary.as.world_id;
            break;
        case TARGET_KIND_ENTITY:
            // The world holding the entity or 3D body; left INVALID when unresolved.
            Universe_FindEntity(&G_Universe, primary.as.entity, &world_id);
            break;
        case TARGET_KIND_CELL:
            world_id = primary.as.cell.world_id;
            break;
        case TARGET_KIND_NONE:
        default:
            break;
    }

    // Stale or unresolved ids (including INVALID_ENTITY_ID) fall back to root.
    return Universe_GetWorldById(&G_Universe, world_id) ? world_id : Universe_GetRootWorldId(&G_Universe);
}

// True while a text box that takes typing has the keyboard focus (including a slider opened for typing). Keyboard
// shortcuts stand aside only then, so typing is never hijacked. A focused button or other non-text element does not
// count: focus stays on whatever was last clicked, so counting it would leave every shortcut dead after a panel click.
bool UIState_TextFieldHasFocus(void)
{
    return G_UIState.focused_element != NULL && IsEditableTextbox(G_UIState.focused_element);
}

// Resolve the context world; never NULL because the id always falls back to the root world.
World *UIState_GetContextWorld(void)
{
    return Universe_GetWorldById(&G_Universe, UIState_GetContextWorldId());
}

// Re-derive the single-valued primary fields (selected_entity_id / selected_body) from the
// set's primary member and fire the change callback when they differ. Called after set toggles
// and per-frame pruning so the back-compat getters and callback track the primary. A non-entity
// or empty primary clears the entity single-fields; cell single-fields are left untouched here
// (cell selection is still driven through UIState_SetSelection).
void UIState_SyncPrimaryFieldsFromSet(void)
{
    EntityId prev_selected_entity_id = G_UIState.selected_entity_id;
    Body2d *prev_selected_body = G_UIState.selected_body;

    TargetRef primary = SelectionSet_Primary();
    if (primary.kind == TARGET_KIND_ENTITY)
    {
        G_UIState.selected_entity_id = primary.as.entity;
        G_UIState.selected_body = Universe_GetBody2d(&G_Universe, primary.as.entity, NULL);
    }
    else
    {
        G_UIState.selected_entity_id = INVALID_ENTITY_ID;
        G_UIState.selected_body = NULL;
    }

    bool selection_changed = prev_selected_entity_id != G_UIState.selected_entity_id ||
                             prev_selected_body != G_UIState.selected_body;
    if (selection_changed && ui_selection_changed_callback)
    {
        ui_selection_changed_callback(G_UIState.selected_entity_id,
                                      G_UIState.selected_body,
                                      G_UIState.selected_cell,
                                      G_UIState.selected_cell_index,
                                      ui_selection_changed_user_data);
    }
}

void UIState_SetSelectionChangedCallback(UIStateSelectionChangedCallback callback, void *user_data)
{
    ui_selection_changed_callback = callback;
    ui_selection_changed_user_data = user_data;
}

void UIState_ClearSelectedEntities(void)
{
    UIState_SetSelectedBody2d(NULL);
}

// Point the cached primary pointer at `object` (the live entity for the unchanged primary id)
// and fire the change callback if the pointer moved. This deliberately does NOT go through
// UIState_SetSelection / UIState_SetSelectedBody2d: those are the single-select WRITE path and
// replace the whole selection set. A pointer re-sync happens whenever the world's object array is
// reallocated or swap-popped (any spawn, deletion or move, e.g. a Launcher firing bolts), so
// routing it through the write path would silently collapse a multi-selection at random moments.
static void UIState_ResyncPrimaryPointer(Body2d *object)
{
    if (G_UIState.selected_body == object)
    {
        return;
    }

    G_UIState.selected_body = object;
    if (ui_selection_changed_callback)
    {
        ui_selection_changed_callback(G_UIState.selected_entity_id,
                                      G_UIState.selected_body,
                                      G_UIState.selected_cell,
                                      G_UIState.selected_cell_index,
                                      ui_selection_changed_user_data);
    }
}

// Keep the cached primary pointer valid after deletes/moves/array growth. Never replaces the
// selection set: dead members are pruned and the primary promoted, moved pointers are re-synced.
void UIState_ValidateSelection(void)
{
    // No primary entity id: only drop a stray cached pointer; the set is left untouched.
    if (G_UIState.selected_entity_id == INVALID_ENTITY_ID)
    {
        UIState_ResyncPrimaryPointer(NULL);
        return;
    }

    Body2d *selected_body = Universe_GetBody2d(&G_Universe, G_UIState.selected_entity_id, NULL);
    if (!selected_body && Universe_FindEntity(&G_Universe, G_UIState.selected_entity_id, NULL))
    {
        // A live 3D body: it has no Body2d pointer (panels resolve it by id), so there is nothing to re-sync.
        UIState_ResyncPrimaryPointer(NULL);
        return;
    }
    if (!selected_body)
    {
        // The primary died (e.g. destroyed by damage). Do NOT clear through UIState_SetSelectedBody2d:
        // that is the single-select write path and empties the whole set, deselecting every other
        // member. Instead prune dead members from the set and promote the surviving primary; the
        // selection only becomes empty when no member is left. The sync also covers a dead id that
        // was not a set member, and fires the change callback when the primary changes.
        UIState_ValidateSelectionSet();
        UIState_SyncPrimaryFieldsFromSet();
        return;
    }

    // The entity is alive but its address moved (array realloc / swap-pop): re-sync the pointer only.
    UIState_ResyncPrimaryPointer(selected_body);
}

// Prune stale members from the selection set so dead ids are purged after deletes/moves that go
// through the existing single paths. Runs each frame alongside the single-pointer re-sync above;
// it only reacts to deletions, it never deletes anything itself. Iterates by index because it
// removes while iterating.
void UIState_ValidateSelectionSet(void)
{
    SelectionSet_EnsureInit();

    bool pruned = false;
    int index = 0;
    while (index < G_UIState.selection_set.count)
    {
        TargetRef *member = (TargetRef *)LArray_Get(&G_UIState.selection_set, index);
        bool stale = false;
        if (member)
        {
            switch (member->kind)
            {
                case TARGET_KIND_ENTITY:
                    // Drop entities (2D bodies or 3D bodies) whose id is no longer live.
                    stale = !EntityRegistry_IsIdActive(member->as.entity) ||
                            !Universe_FindEntity(&G_Universe, member->as.entity, NULL);
                    break;
                case TARGET_KIND_WORLD:
                    // Drop worlds whose id no longer resolves (the root world is always live).
                    stale = Universe_GetWorldById(&G_Universe, member->as.world_id) == NULL;
                    break;
                case TARGET_KIND_CELL:
                    // Validate a cell via its owning world id, then confirm the lattice coordinate
                    // still lies inside that world's grid (a trim shrinks it, dropping selections in the removed
                    // absent margin).
                    {
                        World *member_world = Universe_GetWorldById(&G_Universe, member->as.cell.world_id);
                        stale = !member_world ||
                                Space_IndexFromLattice(&member_world->grid_space.space,
                                                       member->as.cell.lattice_x, member->as.cell.lattice_y) < 0;
                    }
                    break;
                default:
                    stale = true; // A TARGET_KIND_NONE member should never be stored; drop it.
                    break;
            }
        }
        else
        {
            stale = true;
        }

        if (stale)
        {
            LArray_RemoveAt(&G_UIState.selection_set, index);
            pruned = true;
        }
        else
        {
            index++;
        }
    }

    if (pruned)
    {
        // Keep the back-compat single-fields consistent with the pruned set.
        UIState_SyncPrimaryFieldsFromSet();
    }
}

Body2d *UIState_GetSelectedBody2d(void)
{
    // Always validate before exposing the pointer to callers.
    UIState_ValidateSelection();
    return G_UIState.selected_body;
}

EntityId UIState_GetSelectedEntityId(void)
{
    return G_UIState.selected_entity_id;
}

void UIState_SetSelectedCell(Cell *cell, int cell_index)
{
    // Keep cell pointer and index updates atomic from the caller's perspective.
    UIState_SetSelection(G_UIState.selected_body, cell, cell_index);
}

void UIState_ClearSelectedCell(void)
{
    UIState_SetSelectedCell(NULL, -1);
}

// Resolve the currently-selected cell LIVE from the central SelectionSet's primary member each
// call. The clicked cell is already recorded as a TARGET_KIND_CELL ref (world_id + lattice coordinate)
// by Target_ResolveAtPoint / CommitClickSelection, so this derives the selected cell from that
// single source of truth rather than from a cached Cell* field. Resolving by index every call is
// deliberate: cells live in a per-frame-reset DArray and the buffer can be rebuilt, so a retained
// Cell* could dangle; re-resolving here keeps reads and writes landing on the LIVE cell that the
// physics step uses. Returns NULL when the primary selection is not a cell or the ids no longer
// resolve to a live cell.
Cell *UIState_GetSelectedCell(void)
{
    return UIState_ResolveCellRef(SelectionSet_Primary());
}

// Resolve any CELL TargetRef to its live Cell, re-deriving it from the world and lattice
// coordinate each call. Returns NULL for non-cell refs and stale coordinates. Shared by the
// primary-selection getter and the bulk-edit walker.
Cell *UIState_ResolveCellRef(TargetRef ref)
{
    if (ref.kind != TARGET_KIND_CELL)
    {
        return NULL;
    }

    // Resolve the owning world by id (root or nested); a deleted world resolves to NULL.
    World *world = Universe_GetWorldById(&G_Universe, ref.as.cell.world_id);
    if (!world)
    {
        return NULL;
    }

    // Resolve the stored lattice coordinate against the LIVE grid (NULL if outside or no buffer), so the
    // answer stays correct after the world has grown or its grid_origin has shifted.
    return Space_GetCellAtLattice(&world->grid_space.space, ref.as.cell.lattice_x, ref.as.cell.lattice_y);
}

// Report the live dense index of any CELL ref (-1 for a non-cell ref or an unresolved world). The index
// is re-derived from the lattice coordinate each call because it changes when the world grows on the
// left/top.
int UIState_GetCellIndexForRef(TargetRef ref)
{
    if (ref.kind != TARGET_KIND_CELL)
    {
        return -1;
    }
    World *world = Universe_GetWorldById(&G_Universe, ref.as.cell.world_id);
    return world ? Space_IndexFromLattice(&world->grid_space.space, ref.as.cell.lattice_x, ref.as.cell.lattice_y) : -1;
}
// Report the selected cell's index from the SelectionSet primary, or -1 when the primary is not a
// cell. Mirrors UIState_GetSelectedCell's single-source-of-truth derivation.
int UIState_GetSelectedCellIndex(void)
{
    return UIState_GetCellIndexForRef(SelectionSet_Primary());
}
// Report how many entities any CELL ref currently lists in its world's occupancy store (the previous
// tick's mapping), or 0 when the ref is not a cell or does not resolve.
int UIState_GetCellOccupancyForRef(TargetRef ref)
{
    int index = UIState_GetCellIndexForRef(ref);
    World2d *world = (index >= 0) ? Universe_GetWorld2dById(&G_Universe, ref.as.cell.world_id) : NULL; // A 3D world tracks no 2D occupancy
    return world ? CellOccupancy_Count(&world->cell_occupancy, index) : 0;
}
// Report how many entities the selected cell currently lists in its world's occupancy store, or 0
// when the primary is not a cell or the cell does not resolve.
int UIState_GetSelectedCellOccupancy(void)
{
    return UIState_GetCellOccupancyForRef(SelectionSet_Primary());
}// Return the currently active tool (TOOL_NONE when none is active).
ActiveTool UIState_GetActiveTool(void)
{
    return g_active_tool;
}

// Set the active tool. Radio-exclusive: the assignment replaces the previous tool, so activating
// one tool deactivates every other by construction.
void UIState_SetActiveTool(ActiveTool tool)
{
    g_active_tool = tool;
}

// Query whether the given tool is the active one (drives the toolbar button pressed state).
bool UIState_IsToolActive(ActiveTool tool)
{
    return g_active_tool == tool;
}

// Return the active tile type for the cell-paint tool (always a valid palette index).
int UIState_GetActiveTileType(void)
{
    return g_active_tile_type;
}

// Set the active tile type, wrapping it into the palette range (0 .. TilePalette_TypeCount()-1) so
// the stored value is always a drawable index. The palette count comes from the renderer (single
// source of truth) via the exposed accessor and is never duplicated here; negative inputs wrap
// correctly and a degenerate count (< 1) falls back to 0.
void UIState_SetActiveTileType(int tile_type)
{
    int count = TilePalette_TypeCount();
    if (count < 1)
    {
        g_active_tile_type = 0;
        return;
    }
    int wrapped = tile_type % count;
    if (wrapped < 0)
    {
        wrapped += count;
    }
    g_active_tile_type = wrapped;
}

// Advance the active tile type to the next palette index, wrapping 0->1->..->(count-1)->0. Driven
// by the cycle toolbar button; returns the new active type.
int UIState_CycleActiveTileType(void)
{
    UIState_SetActiveTileType(g_active_tile_type + 1);
    return g_active_tile_type;
}

// Return the active prefab index for the spawn tool (always a valid catalogue index, or 0 when the
// catalogue is empty).
int UIState_GetActivePrefab(void)
{
    return g_active_prefab;
}

// Set the active prefab, wrapping it into the catalogue range (0 .. Catalogue_Count()-1) so the
// stored value is always a valid entry index. The count comes from the catalogue (single source of
// truth) and is never duplicated here; negative inputs wrap correctly and an empty catalogue
// (count < 1) falls back to 0. Mirrors UIState_SetActiveTileType.
void UIState_SetActivePrefab(int index)
{
    int count = Catalogue_Count();
    if (count < 1)
    {
        g_active_prefab = 0;
        return;
    }
    int wrapped = index % count;
    if (wrapped < 0)
    {
        wrapped += count;
    }
    g_active_prefab = wrapped;
}

// Advance the active prefab to the next catalogue index, wrapping back to 0. Driven by the cycle
// toolbar button; returns the new active prefab index.
int UIState_CycleActivePrefab(void)
{
    UIState_SetActivePrefab(g_active_prefab + 1);
    return g_active_prefab;
}

// Report whether the in-world geometry editor is currently active.
bool UIState_IsGeometryEditActive(void)
{
    return g_geometry_edit_active;
}

// Set the geometry-editor active state explicitly (independent of the active tool).
void UIState_SetGeometryEditActive(bool active)
{
    g_geometry_edit_active = active;
}

// Flip the geometry-editor active state; returns the new state. Driven by the toolbar toggle
// command (CMD_TOGGLE_GEOMETRY_EDIT).
bool UIState_ToggleGeometryEdit(void)
{
    g_geometry_edit_active = !g_geometry_edit_active;
    return g_geometry_edit_active;
}

void InitUI(void)
{
    (void)UIPalette_GetActive(); // Seeds the live palette with the Harbor default on first use.

    // Register XML element builders once before any panels are created
    UILoader_RegisterDefaultBuilders();

    // Init Global UI State
    UIState_SetSelection(NULL, NULL, -1);
    G_UIState.focused_element = NULL;
    InitUtilityPanel();
    InitVisualPanel();
    InitWorldManagerSystem();
    InitStateManagerSystem();
    InitPopupMenu();
    InitInfoStrip();
    InitDetailStrip();
    InitToolbar();
    ConfirmDialog_Init(); // Last, so it is built after (and draws over) every other panel.
}

// Tears down every UI tree, panel, transient input state and drag capture.
void DestroyUI(void)
{
    // Remove text/focus state before any elements are freed to avoid stale pointers.
    ResetUIInputState();

    // Drop any in-flight drag capture so freed elements are not referenced.
    DragInteraction_ResetContext(DRAG_CONTEXT_UI);
    DragInteraction_ResetContext(DRAG_CONTEXT_GAME);

    // Clear popup visibility and submenu state while its elements are still valid.
    HidePopupMenu();
    ToolOptions_Destroy();
    Dropdown_Destroy(); // Closed first (its owner reverts any preview), before the panels it points into go

    // Each panel owns and disposes its root, views, selectors, and cached pointers.
    DestroyWorldManagerSystem();
    DestroyUtilityPanel();
    DestroyVisualPanel();
    DestroyPopupMenu();
    DestroyStateManagerSystem();
    DestroyInfoStrip();
    DestroyDetailStrip();
    DestroyToolbar();
    ConfirmDialog_Dispose();

    // Destroy the global element pool so the next allocation creates a clean pool.
    Pool *ui_element_pool = GetUIElementPool();
    if (ui_element_pool)
    {
        PoolDestroy(ui_element_pool);
        SetUIElementPool(NULL);
    }

}

// Rebuilds the complete UI from the same initialisation path used at startup.
void ResetUI(void)
{
    // Capture memory snapshots around each phase so reset-time growth can be attributed precisely.
    size_t bytes_before = GetCurrentMemoryAllocated();

    DestroyUI();

    size_t bytes_after_destroy = GetCurrentMemoryAllocated();
    LOG_INFO("[UI] Reset destroy phase: %.2f kB -> %.2f kB (delta %+0.2f kB)\n",
           (double)bytes_before / 1024.0,
           (double)bytes_after_destroy / 1024.0,
           ((double)bytes_after_destroy - (double)bytes_before) / 1024.0);

    InitUI();

    size_t bytes_after_init = GetCurrentMemoryAllocated();
    LOG_INFO("[UI] Reset init phase: %.2f kB -> %.2f kB (delta %+0.2f kB)\n",
           (double)bytes_after_destroy / 1024.0,
           (double)bytes_after_init / 1024.0,
           ((double)bytes_after_init - (double)bytes_after_destroy) / 1024.0);
}

InputRouteResult UpdateUISystem(const InputFrame *input)
{
    if (!input)
    {
        return INPUT_ROUTE_IGNORED;
    }

    // Read-only hover resolution for the info strip. This only reads the pointer position and
    // must run every frame irrespective of routing, so it sits ahead of the route-claim logic
    // and never consumes input.
    InfoStrip_UpdateHover(input);
    // An open dropdown list reports its hovered item and closes on Esc or a press outside it, before the panels see
    // the press (a press outside it still reaches whatever is under the pointer).
    Dropdown_Update(input);
    ToolOptions_Update(input); // Likewise the tool options card (closes on Esc or a press outside it)

    int mouse_x = (int)input->pointer_position.x;
    int mouse_y = (int)input->pointer_position.y;
    UIElement *popup_root = GetPopupMenuRoot();
    // The Entity Mgmt (state manager) panel now occupies the state manager viewport slot, so clicks over
    // state_manager_viewport must count as UI (that is what lets its ViewSelector tabs and controls take
    // input).
    bool cursor_in_ui = Dropdown_ContainsPixel(input->pointer_position) ||
                        ToolOptions_ContainsPixel(input->pointer_position) ||
                        ViewportRegion_ContainsPixel(&toolbar_viewport, input->pointer_position) ||
                        ViewportRegion_ContainsPixel(&state_manager_viewport, input->pointer_position) ||
                        ViewportRegion_ContainsPixel(&rpanel_viewport, input->pointer_position) ||
                        ViewportRegion_ContainsPixel(&utility_panel_viewport, input->pointer_position) ||
                        ViewportRegion_ContainsPixel(&visual_panel_viewport, input->pointer_position) ||
                        // Popup: treat the click as UI when the pointer is over ANY popup
                        // element (main column OR a submenu), not just the popup root's box.
                        // The root is a FILL element shifted to the click point, so its box
                        // shrinks away from submenus sitting at a +x local offset; hit-testing
                        // the whole subtree (same GetElementAt the input dispatch uses) keeps
                        // submenu clicks in UI while empty space still falls through to the game.
                        (IsPopupMenuVisible() && popup_root &&
                         GetElementAt(popup_root, (Vector2d){(float)mouse_x, (float)mouse_y}) != NULL);
    bool cursor_in_game_viewport = ViewportRegion_ContainsPixel(&game_viewport, input->pointer_position);

    // Any click outside the UI should drop UI keyboard focus so world/game actions can proceed.
    if (!cursor_in_ui && (input->left_pressed || input->right_pressed))
    {
        ClearUIFocus();
    }

    // (A right click while a transform handle is dragged cancels that drag instead of opening the menu.)
    if (cursor_in_game_viewport && input->right_pressed && !ToolOptions_ContainsPixel(input->pointer_position) &&
        !TransformGizmo_IsDragging())
    {
        if (IsPopupMenuVisible())
        {
            HidePopupMenu();
        }
        else
        {
            // The popup spawns at the pointer on the picked world's floor plane (the ground point when none is raised).
            Vector2d popup_pixel = {(float)mouse_x, (float)mouse_y};
            PointerPick popup_pick;
            Target_PickWorldAtPixel(&G_Universe, ResolvePixelToWorldFrame(&G_Universe.root_world.base, popup_pixel),
                                    popup_pixel, &popup_pick);
            ShowPopupMenu(popup_pick.root_point);
        }
        cursor_in_ui = true;
    }

    DragInteractionState *drag_ctx = DragInteraction_BeginContextFrame(DRAG_CONTEXT_UI, input);
    ProcessUIInput(input, cursor_in_ui);
    InputRouteResult result = INPUT_ROUTE_IGNORED;
    if (drag_ctx->has_capture && (input->left_down || input->left_released))
    {
        result = INPUT_ROUTE_CAPTURED;
    }
    else if (cursor_in_ui)
    {
        result = INPUT_ROUTE_BLOCKED;
    }
    DragInteraction_EndContextFrame(DRAG_CONTEXT_UI, input);
    return result;
}

void DrawUI()
{
    PROFILE_BEGIN(PROF_UI);
    DrawWorldManagerSystem();
    DrawStateManagerSystem();
    DrawUtilityPanel();
    DrawVisualPanel();
    DrawPopupMenu();
    Dropdown_Draw(); // Over the panel that opened it
    ToolOptions_Draw(); // Over the game viewport, beside the toolbar
    DrawInfoStrip();
    DrawDetailStrip();
    DrawToolbar();
    ConfirmDialog_Draw(); // Topmost: the modal dialog covers everything else.
    PROFILE_END(PROF_UI);
}

void UpdateUISpace(UIElement *root_element, UIBox seed_box)
{
    if (!root_element)
    {
        return;
    }

    UI_LayoutSubtree(root_element, seed_box);
}
