/**********************************************************************************************
*
UI SYSTEM MODULE
*
**********************************************************************************************/
#ifndef UI_SYSTEM_H
#define UI_SYSTEM_H
#include "common/common.h"
#include "input/drag_interaction.h"
#include "input/pointer_input.h"
#include "math/cvectors.h"
#include "ui/ui.h"
#include "camera/camera.h"
#include "world/target_resolver.h"
#include "system/ui_palette.h" // Palettes, colour roles and surface styles (split out of this header).

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------


// Active tool for the vertical tool toolbar. Tools are radio-exclusive: at most one is active at
// a time. TOOL_NONE is the default (no additive tool action runs). A tool is purely additive and
// never suppresses the normal selection/drag/marquee input; its action is hung off the
// confirmed-click commit site so a genuine drag never sprays the action.
typedef enum ActiveTool
{
	TOOL_NONE = 0,   // No tool active; only normal selection/drag/marquee behaviour runs.
	TOOL_NUDGE,      // Nudge tool: a confirmed click adds a random-direction linear impulse.
	TOOL_CELL_PAINT, // Cell paint tool: a confirmed click marks the cell under the pointer PRESENT.
	TOOL_SPAWN,      // Spawn tool: a confirmed click places the active prefab into the root world.
	TOOL_BLAST,      // Blast tool: a confirmed click on a 3D body sets off a blast there (MatterSystem_Blast).
	TOOL_MATTER_PAINT, // Matter paint tool: a press-and-drag on the SELECTED matter object paints its cells with the
	                   // matter card's active material (a stroke; it takes the press instead of a move or marquee).
} ActiveTool;

// Forward declarations keep selection APIs lightweight without pulling full physics/world headers.
typedef struct Newtonoid2d Newtonoid2d;
typedef struct Cell Cell;
typedef void (*UIStateSelectionChangedCallback)(EntityId selected_object_id,
												const Newtonoid2d *selected_object,
												const Cell *selected_cell,
												int selected_cell_index,
												void *user_data);



//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------
// Default UI Properties
extern const Size ui_standard_control_size;
extern const Size ui_standard_textfield_input_size;
extern const Size ui_standard_container_size;
extern const Size ui_fill_container_size;
extern const Vector2d ui_standard_container_padding;
extern const Vector2d ui_standard_field_padding;
// Padding inside a boxed section (6 UI px).
extern const Vector2d ui_section_padding;
// ViewHost / View padding added on top of the root padding (root 5 + 1 = 6 px panel inset).
extern const Vector2d ui_host_padding;
// Root padding for the read-only info / detail strips (5 px horizontal inset, no vertical).
extern const Vector2d ui_strip_host_padding;
// Fallback text-field label column width, used until the per-section column pass has run.
extern const float ui_standard_textfield_label_width;
extern const Size ui_standard_button_size;
// Icon-only tool/toggle button size (34 x 25 UI px), used by the toolbar.
extern const Size ui_standard_icon_button_size;
// Container title label size: width hugs the measured text, height stays fixed at 0.5.
extern const Size ui_title_size;
extern const Vector2d ui_standard_button_padding;
// Padding of tabs and tab-like options (they hug their text plus this on both sides).
extern const Vector2d ui_standard_tab_padding;
extern const Size ui_standard_selector_container_size;
extern const Size ui_standard_selector_button_size;
extern const Layout ui_standard_stack_spacing;
// Stacked spacing between a panel's top-level blocks (header, tabs, sections): 6 px.
extern const Layout ui_view_stack_spacing;
extern const Layout ui_standard_stack_wrap_spacing;
extern const Layout ui_standard_inline_wrap_spacing;
extern const Layout ui_standard_inline_spacing;
extern const Layout ui_zero_inline_spacing;

InputRouteResult UpdateUISystem(const InputFrame *input);

// Centralised selection setters reduce cross-module direct writes to UI state.
void UIState_SetSelectedBody2d(Newtonoid2d *object);
void UIState_SetSelectedEntityById(EntityId entity_id);
void UIState_SetSelection(Newtonoid2d *object, Cell *cell, int cell_index);
void UIState_SetSelectionChangedCallback(UIStateSelectionChangedCallback callback, void *user_data);
void UIState_ClearSelectedEntities(void);
void UIState_ValidateSelection(void);
// Prune stale (deleted/out-of-range) members from the central selection set; call once per frame.
void UIState_ValidateSelectionSet(void);
Newtonoid2d *UIState_GetSelectedBody2d(void);
EntityId UIState_GetSelectedEntityId(void);
void UIState_SetSelectedCell(Cell *cell, int cell_index);
void UIState_ClearSelectedCell(void);
Cell *UIState_GetSelectedCell(void);
int UIState_GetSelectedCellIndex(void);
int UIState_GetCellIndexForRef(TargetRef ref);     // Live dense index of any CELL ref (-1 if not a cell / unresolved).
int UIState_GetCellOccupancyForRef(TargetRef ref); // Occupancy count of any CELL ref (0 if not a cell / unresolved).
int UIState_GetSelectedCellOccupancy(void); // Entities listed in the selected cell's occupancy store entry (0 if none).

// Central mixed SelectionSet operations. The set (TargetRef entries owned in G_UIState) is the
// source of truth for multi-selection; the single-valued getters above mirror its primary member.
void SelectionSet_Clear(void);                 // Empty the set (retaining capacity).
bool SelectionSet_Contains(TargetRef ref);     // True when an equal ref is already present.
int SelectionSet_Count(void);                  // Number of members currently selected.
void SelectionSet_Add(TargetRef ref);          // Add a member (idempotent; ignores TARGET_KIND_NONE).
bool SelectionSet_Remove(TargetRef ref);       // Remove an equal member; returns whether removed.
void SelectionSet_Toggle(TargetRef ref);       // Remove if present, otherwise add.
bool SelectionSet_Get(int index, TargetRef *out); // Member at index; false if out of range (no allocation).
Cell *UIState_ResolveCellRef(TargetRef ref);   // Live Cell* for a CELL ref, or NULL (stale / wrong kind).
TargetRef SelectionSet_Primary(void);          // Last-added member, or a TARGET_KIND_NONE ref if empty.

// Re-derive the single-valued primary fields from the set's primary member, firing the
// selection-changed callback when they actually change. Called after set toggles/pruning so the
// back-compat getters stay consistent with the set.
void UIState_SyncPrimaryFieldsFromSet(void);

// Context world: the single "current world", derived on every call from SelectionSet_Primary() (no
// stored copy). World primary -> that world; entity/cell primary -> its owning world; empty set or
// stale primary -> root. Always a live world's id (the root world's id as the fallback), never
// INVALID_ENTITY_ID; use Universe_IsRootWorldId to tell the root from a nested world.
EntityId UIState_GetContextWorldId(void);
// True while an editable text box (or a slider opened for typing) has the keyboard focus; shortcuts check this, not
// whether anything at all is focused, so a clicked button does not block them.
bool UIState_TextFieldHasFocus(void);
// The context world itself; never NULL (the root world when the context id is the root's).
World2d *UIState_GetContextWorld(void);

// Active-tool state for the tool toolbar (radio-exclusive). The toolbar buttons query the active
// tool for their pressed/unpressed visual, and setting a tool replaces the active tool.
// Return the currently active tool (TOOL_NONE when no tool is active).
ActiveTool UIState_GetActiveTool(void);
// Set the active tool. Radio-exclusive: assigning a tool replaces the previous one, which
// deactivates every other tool by construction.
void UIState_SetActiveTool(ActiveTool tool);
// Query whether a specific tool is the active one (used by toolbar button bindings).
bool UIState_IsToolActive(ActiveTool tool);

// Active tile type for the cell-paint tool (module-owned, like the active tool). The paint-commit
// reads this to stamp painted cells; the cycle toolbar button advances it. The stored value is
// always clamped/wrapped to the shared tile palette range (0 .. TilePalette_TypeCount()-1).
// Return the current active tile type.
int  UIState_GetActiveTileType(void);
// Set the active tile type, clamped/wrapped into the palette range so it is always a valid index.
void UIState_SetActiveTileType(int tile_type);
// Advance the active tile type to the next palette index (wraps back to 0); returns the new value.
int  UIState_CycleActiveTileType(void);

// Active prefab for the spawn tool (module-owned, like the active tile type). The spawn commit uses
// this to choose the catalogue entry; the cycle toolbar button advances it. The stored value is
// always clamped/wrapped to the catalogue range (0 .. Catalogue_Count()-1).
// Return the current active prefab index.
int  UIState_GetActivePrefab(void);
// Set the active prefab, clamped/wrapped into the catalogue range so it is always a valid index
// (or 0 when the catalogue is empty).
void UIState_SetActivePrefab(int index);
// Advance the active prefab to the next catalogue index (wraps back to 0); returns the new value.
int  UIState_CycleActivePrefab(void);

// Independent on/off state for the in-world geometry (vertex) editor (module-owned, like the
// active tool). It is NOT radio-exclusive with the tools and is NOT a debug overlay; the geometry
// editor's single enable gate reads it together with a non-NULL selection.
// Report whether the geometry editor is currently active.
bool UIState_IsGeometryEditActive(void);
// Set the geometry-editor active state explicitly (independent of the active tool).
void UIState_SetGeometryEditActive(bool active);
// Flip the geometry-editor active state (driven by the toolbar toggle); returns the new state.
bool UIState_ToggleGeometryEdit(void);
//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
// void UpdateUISystem(int mouse_x, int mouse_y);
void UpdateUISpace(UIElement *root_element, UIBox seed_box);
void DestroyUI(void);
void ResetUI(void);

#endif
