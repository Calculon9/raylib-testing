/**********************************************************************************************
*
INFO STRIP SYSTEM MODULE (implementation)
*
Loads info_strip.xml, mounts it as a single-view ViewHostSystem against the info-strip viewport, and
feeds two read-only BIND_STRING labels: the hovered target and the current selection. Both are
expressed through the universal TargetRef resolver (Target_ResolveAtPoint / Target_Describe).
The hover ref is recomputed each frame from the pointer position by InfoStrip_UpdateHover,
which is strictly read-only with respect to input routing.
*
**********************************************************************************************/
#include "system/ui/info_strip_system.h"

#include <string.h>

#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/viewport_system.h"
#include "system/ui_system.h"
#include "ui/ui.h"
#include "ui/binding.h"
#include "world/universe.h"
#include "world/world2d_internal.h" // ResolvePixelToWorldFrame
#include "world/target_resolver.h"
#include "entities/entity_registry.h" // EntityRegistry_IsIdActive
#include "system/ui/ui_state.h"       // G_UIState.selection_set (set tally)
#include <stdio.h>                     // snprintf for the count summary
#include "persistence/scene_io.h"      // SceneIO_StatusText (save/load status field)
#include "editor/transform_gizmo.h"    // TransformGizmo_GetMode (what the editing tools act on)
#include "system/ui/body3d_fields.h"   // Body3dFields_SelectedBody / ActivePiece / SelectedPiece
#include "system/ui/collider2d_fields.h" // Collider2dFields_SelectedBody / ActivePiece

// ============================================================================
// Panel + hover state (module-owned)
// ============================================================================
static ViewHostSystem *info_strip = NULL;

// The persistent hovered target. There is no engine-wide hover state today, so the strip owns
// it here: InfoStrip_UpdateHover writes it each frame; the hover query reads it. A plain value
// (not a pointer) keeps it stale-safe and avoids any allocation.
static TargetRef info_strip_hover_ref = {0};

// Stable backing buffers for the BIND_STRING query results. Binding_FormatValue copies the
// value.as.s string into the element's own text buffer during the per-frame refresh, but the
// pointer must stay valid for the duration of that call, so panel-owned storage is used
// (mirroring how textbox text buffers are owned). Sized generously for the composed labels.
static char info_strip_hover_text[160];
static char info_strip_selection_text[160];

// Retained pointer state for the cursor-coordinate shims. InfoStrip_UpdateHover captures the
// current pointer pixel and whether it lies inside the game viewport each frame; the two coord
// query shims then convert that pixel into world frames at binding-refresh time. Panel-owned
// backing buffers hold the formatted labels (BIND_STRING lifetime — never stack locals).
static Vector2d info_strip_pointer_pixel = {0};  // Last pointer pixel captured this frame.
static bool     info_strip_pointer_in_view = false; // Pointer inside game_viewport this frame.
// What is under the pointer, picked once per frame by InfoStrip_UpdateHover; the hover ref and both coord labels read it.
// Overwritten every update, so it never goes stale (world_id is INVALID_ENTITY_ID until the first update).
static PointerPick info_strip_hover_pick = {.world_id = INVALID_ENTITY_ID, .cell_index = -1};
static char     info_strip_rootcoords_text[64];  // Backing buffer for the Root coord label.
static char     info_strip_childcoords_text[64]; // Backing buffer for the Child coord label.
static char     info_strip_tile_text[32];        // Backing buffer for the active paint-tile label.

// ============================================================================
// Binding query shims (return BIND_STRING)
// ============================================================================

// Compose the hover label from the stored hover ref. Returns a BIND_STRING value pointing at
// the panel-owned buffer; the key is unused (a single hover source).
static BindingValue InfoStrip_QueryHoverLabel(int key)
{
    (void)key;
    Target_Describe(info_strip_hover_ref, info_strip_hover_text, sizeof(info_strip_hover_text));
    return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_hover_text };
}

// Compose the selection label from the central selection set. An empty set reports "nothing";
// exactly one member is described with the existing single-target label; more than one member is
// summarised as a count tally by TargetKind (e.g. "Selection: 3 entities, 1 world"). The set is
// the source of truth, so the primary member is read via SelectionSet_Primary for the single case.
static BindingValue InfoStrip_QuerySelectionLabel(int key)
{
    (void)key;

    int count = SelectionSet_Count();

    if (count <= 0)
    {
        // Empty selection: keep the existing neutral "none" output.
        Target_Describe((TargetRef){ .kind = TARGET_KIND_NONE }, info_strip_selection_text,
                        sizeof(info_strip_selection_text));
        return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_selection_text };
    }

    if (count == 1)
    {
        // Single member: preserve today's single-target label via the set's primary.
        Target_Describe(SelectionSet_Primary(), info_strip_selection_text,
                        sizeof(info_strip_selection_text));
        return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_selection_text };
    }

    // More than one member: tally kinds over the set and compose a count summary.
    int entity_count = 0;
    int world_count = 0;
    int cell_count = 0;
    TargetRef *member = NULL;
    LArray_ForEach(&G_UIState.selection_set, TargetRef*, member)
    {
        switch (member->kind)
        {
            case TARGET_KIND_ENTITY: entity_count++; break;
            case TARGET_KIND_WORLD:  world_count++;  break;
            case TARGET_KIND_CELL:   cell_count++;   break;
            default: break;
        }
    }

    // Build "Selection: N bodies, M worlds, K cells" (bodies of either kind), omitting zero-count kinds and pluralising
    // per tally. Writes are length-checked so the panel-owned buffer never overflows.
    int offset = 0;
    offset += snprintf(info_strip_selection_text + offset,
                       sizeof(info_strip_selection_text) - (size_t)offset, "Selection: ");

    bool first = true;
    if (entity_count > 0 && offset < (int)sizeof(info_strip_selection_text))
    {
        offset += snprintf(info_strip_selection_text + offset,
                           sizeof(info_strip_selection_text) - (size_t)offset,
                           "%d %s", entity_count, entity_count == 1 ? "body" : "bodies");
        first = false;
    }
    if (world_count > 0 && offset < (int)sizeof(info_strip_selection_text))
    {
        offset += snprintf(info_strip_selection_text + offset,
                           sizeof(info_strip_selection_text) - (size_t)offset,
                           "%s%d %s", first ? "" : ", ", world_count,
                           world_count == 1 ? "world" : "worlds");
        first = false;
    }
    if (cell_count > 0 && offset < (int)sizeof(info_strip_selection_text))
    {
        snprintf(info_strip_selection_text + offset,
                 sizeof(info_strip_selection_text) - (size_t)offset,
                 "%s%d %s", first ? "" : ", ", cell_count,
                 cell_count == 1 ? "cell" : "cells");
    }

    return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_selection_text };
}

// Compose the ROOT cursor-coordinate label. Always present: converts the last captured pointer
// pixel into the root world's frame via ResolvePixelToWorldFrame and reports "Root: (x, y)" with
// one decimal per axis. When the pointer is outside the game viewport the strip shows "Root: -"
// (dash) so no stale coordinate is displayed, mirroring the child field's empty convention.
// Returns a BIND_STRING value pointing at the panel-owned buffer; the key is unused.
static BindingValue InfoStrip_QueryRootCoords(int key)
{
    (void)key;

    if (!info_strip_pointer_in_view)
    {
        // Pointer not over the world view: show a dash rather than a stale coordinate.
        snprintf(info_strip_rootcoords_text, sizeof(info_strip_rootcoords_text), "Root: -");
        return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_rootcoords_text };
    }

    // The pointer in root space: on the picked world's floor plane (the shared hover pick), so a raised 3D world reads
    // where it is drawn. Before the first hover update, the plain ground conversion.
    Vector2d uni = (info_strip_hover_pick.world_id != INVALID_ENTITY_ID)
                       ? info_strip_hover_pick.root_point
                       : ResolvePixelToWorldFrame(&G_Universe.root_world.base, info_strip_pointer_pixel);
    snprintf(info_strip_rootcoords_text, sizeof(info_strip_rootcoords_text),
             "Root: (%.1f, %.1f)", (double)uni.x, (double)uni.y);
    return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_rootcoords_text };
}

// Compose the CHILD cursor-coordinate label. Shown only when the pointer hovers a nested/child
// world (same detection the hover field uses via Universe_FindWorldAt): over a nested world the
// pointer is converted into THAT world's local frame and reported as "Child: (x, y)". Over the
// root world or empty space it shows "Child: -". Universe_FindWorldAt returns a nested world's id,
// or INVALID_ENTITY_ID for the none/root case (it never returns the root id); only a nested world
// that resolves populates the coordinates, so the none/root case renders the dash.
// The current/selected world is deliberately NOT used as a fallback. Returns a BIND_STRING value
// pointing at the panel-owned buffer; the key is unused.
static BindingValue InfoStrip_QueryChildCoords(int key)
{
    (void)key;

    if (!info_strip_pointer_in_view)
    {
        // Pointer not over the world view: nothing to report for the child frame.
        snprintf(info_strip_childcoords_text, sizeof(info_strip_childcoords_text), "Child: -");
        return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_childcoords_text };
    }

    // The world under the pointer is the one the hover field uses: the shared hover pick (a raised 3D world where it is
    // drawn, else the nested world under the ground point).
    EntityId child_world_id = info_strip_hover_pick.world_id;
    World *child_world = Universe_IsRootWorldId(&G_Universe, child_world_id)
                               ? NULL
                               : Universe_GetWorldById(&G_Universe, child_world_id);

    // Only a resolved nested world yields a child-frame coordinate; the none/root case falls through to the dash.
    if (child_world)
    {
        // The pointer in the nested world's local frame (on its floor plane).
        Vector2d child = info_strip_hover_pick.local_point;
        // The coordinates are in the deepest world's OWN local frame. A root-level world keeps the plain label; a hosted
        // world names its depth and slot so the frame is unambiguous.
        int depth = Universe_GetDepth(&G_Universe, child_world_id);
        if (depth >= 2)
        {
            snprintf(info_strip_childcoords_text, sizeof(info_strip_childcoords_text),
                     "Child d%d #%u: (%.1f, %.1f)", depth, (unsigned)EntityId_GetSlotIndex(child_world_id),
                     (double)child.x, (double)child.y);
        }
        else
        {
            snprintf(info_strip_childcoords_text, sizeof(info_strip_childcoords_text),
                     "Child: (%.1f, %.1f)", (double)child.x, (double)child.y);
        }
    }
    else
    {
        // Root world or empty space: no child frame to report.
        snprintf(info_strip_childcoords_text, sizeof(info_strip_childcoords_text), "Child: -");
    }

    return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_childcoords_text };
}

// Compose the ACTIVE PAINT tile-type label. Read-only: reports the UIState active tile type so the
// user always knows what a paint click will stamp. Returns a BIND_STRING value pointing at the
// panel-owned buffer; the key is unused.
static BindingValue InfoStrip_QueryActiveTile(int key)
{
    (void)key;
    snprintf(info_strip_tile_text, sizeof(info_strip_tile_text), "Tile: %d",
             UIState_GetActiveTileType());
    return (BindingValue){ .type = BIND_STRING, .as.s = info_strip_tile_text };
}

// Seconds a save/load status line stays visible in the strip before it clears.
#define INFO_STRIP_STATUS_SECONDS 4.0f

// What the editing tools act on now, so LOOK and COLLIDER edits are never mistaken for each other: "Editing: collider
// piece 2 of 3" while the COLLIDER tab gives the transform tool or geometry editor a chosen piece (a 3D body's geometry
// editor always edits its chosen piece), "Editing: look outline" for a 2D body's outline in the geometry editor,
// "Editing: whole object" for the transform tool without a piece. NULL when neither tool is on or nothing is selected.
static const char *InfoStrip_EditingText(void)
{
    static char text[64];
    const bool geometry_edit = UIState_IsGeometryEditActive();
    const bool transform = TransformGizmo_GetMode() != TRANSFORM_GIZMO_OFF;
    const Body3d *body = Body3dFields_SelectedBody();
    const Body2d *entity = body ? NULL : Collider2dFields_SelectedBody();
    if ((!geometry_edit && !transform) || (!body && !entity))
    {
        return NULL;
    }
    const int pieces = body ? body->piece_count : entity->collider.piece_count;
    int piece = body ? Body3dFields_ActivePiece(body) : Collider2dFields_ActivePiece(entity);
    if (piece < 0 && geometry_edit && body && !(body->id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(body->id)))
    {
        piece = Body3dFields_SelectedPiece(body); // The 3D geometry editor's handles are the chosen piece's
    }
    if (piece >= 0)
    {
        snprintf(text, sizeof text, "Editing: collider piece %d of %d", piece + 1, pieces);
        return text;
    }
    if (geometry_edit && entity)
    {
        return "Editing: look outline";
    }
    return transform ? "Editing: whole object" : NULL;
}

// Report the latest save/load status line while it is younger than INFO_STRIP_STATUS_SECONDS, else what the editing
// tools act on (InfoStrip_EditingText), else an empty string. Returns a BIND_STRING value; the key is unused.
static BindingValue InfoStrip_QueryStatus(int key)
{
    (void)key;
    float age_seconds = 0.0f;
    const char *text = SceneIO_StatusText(&age_seconds);
    if (text && text[0] != '\0' && age_seconds <= INFO_STRIP_STATUS_SECONDS)
    {
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    const char *editing = InfoStrip_EditingText();
    return (BindingValue){ .type = BIND_STRING, .as.s = editing ? editing : "" };
}

// Write the strip's rendered text (selection, hover and status labels) as one text line, for the UI-state log hotkey.
void InfoStrip_DescribeUiState(char *out, size_t bytes)
{
    const char *selection = InfoStrip_QuerySelectionLabel(0).as.s;
    const char *hover = InfoStrip_QueryHoverLabel(0).as.s;
    const char *status = InfoStrip_QueryStatus(0).as.s;
    snprintf(out, bytes, "selection='%s' hover='%s' status='%s'", selection, hover, status);
}
// ============================================================================
// UI loader resolvers (application-specific)
// ============================================================================

// Resolve the strip's binding names to query sources returning BIND_STRING values. Six names
// are recognised: "infostrip.hover", "infostrip.selection", "infostrip.rootcoords",
// "infostrip.childcoords", "infostrip.tile" and "infostrip.status"; anything else is unresolved.
static UIBinding InfoStrip_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;

    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }

    if (!strcmp(binding_string, "infostrip.hover"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QueryHoverLabel,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    if (!strcmp(binding_string, "infostrip.selection"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QuerySelectionLabel,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    if (!strcmp(binding_string, "infostrip.rootcoords"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QueryRootCoords,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    if (!strcmp(binding_string, "infostrip.childcoords"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QueryChildCoords,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    if (!strcmp(binding_string, "infostrip.status"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QueryStatus,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    if (!strcmp(binding_string, "infostrip.tile"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = InfoStrip_QueryActiveTile,
            .query_key = 0,
            .value_type = BIND_STRING,
        };
    }

    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// The strip has no command buttons; every action name resolves to none.
static int InfoStrip_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)cmd_string;
    (void)ctx;
    return 0;
}

// ============================================================================
// Per-frame hover update (read-only)
// ============================================================================

// Recompute the hovered TargetRef from the pointer position. It only READS
// input->pointer_position, converts it to the universe root frame with ResolvePixelToWorldFrame
// (as the diagnostics hover probe does), and resolves a target. It never consumes input and is
// not part of the route-claim protocol.
void InfoStrip_UpdateHover(const InputFrame *input)
{
    if (!input)
    {
        // No input this frame: the coord shims must not report a stale pixel.
        info_strip_pointer_in_view = false;
        return;
    }

    // Capture the pointer pixel for the coord shims, and compute the viewport gate ONCE so the
    // hover ref and the coord fields share a single source of truth for "pointer in view".
    info_strip_pointer_pixel = input->pointer_position;
    info_strip_pointer_in_view =
        ViewportRegion_ContainsPixel(&game_viewport, input->pointer_position);

    // Gate on the game viewport: only the world view should contribute a hover target. When the
    // pointer is over a UI panel or outside the world view entirely, report "nothing" rather
    // than narrating the world content occluded beneath the panel.
    if (!info_strip_pointer_in_view)
    {
        info_strip_hover_ref = (TargetRef){0};
        info_strip_hover_ref.kind = TARGET_KIND_NONE;
        return;
    }

    // Pixel -> universe (root-world-local) point, matching the existing hover/pick convention.
    Vector2d universe_point = ResolvePixelToWorldFrame(&G_Universe.root_world.base, input->pointer_position);
    // Pass the raw pixel too: the resolver uses it for the basis-correct per-world local point,
    // so hover highlighting is now correct under a non-orthonormal basis (same fix as selection).
    // One pick per frame, shared by the hover ref and the two coord labels.
    Target_PickWorldAtPixel(&G_Universe, universe_point, input->pointer_position, &info_strip_hover_pick);
    info_strip_hover_ref = Target_ResolveAtPick(&G_Universe, input->pointer_position, &info_strip_hover_pick);
}

// ============================================================================
// Lifecycle
// ============================================================================

// Load info_strip.xml and mount it as a single-view strip against the game viewport.
void InitInfoStrip(void)
{
    if (info_strip)
    {
        return;
    }

    // 1) Load the authoritative markup with the strip's own resolvers (no view-type resolver:
    //    the strip is a single Container root, not a multi-view ViewHost).
    UIElement *root = UILoader_LoadFromFileWithResolvers(
        UI_COMPONENTS_DIR "/info_strip.xml",
        UIPalette_GetActive(),
        InfoStrip_ResolveBinding,
        InfoStrip_ResolveCommand,
        NULL,
        NULL);

    if (!root)
    {
        // XML is the single authoritative source; a load failure is an asset/build error.
        LOG_ERROR("InitInfoStrip: failed to load info_strip.xml; info strip will not render");
        return;
    }

    // 2) Build the host against the dedicated info-strip viewport band (carved from the top of
    //    the central column by InitViewportLayout), build its real root, and re-parent the XML
    //    container under it (NEVER info_strip->root = root - that is the dangling-root bug).
    //    Mounting against info_strip_viewport (not game_viewport) keeps the strip in its own
    //    reserved screen region so it never overlaps the world render area.
    info_strip = ViewHostSystem_Create(&info_strip_viewport, 1.0f, ui_strip_host_padding,
                                       UIPalette_GetActive(), ui_standard_stack_spacing);
    if (!info_strip)
    {
        DisposeUIElement(root);
        return;
    }

    ViewHostSystem_InitRoot(info_strip);     // Real UI_ELEMENT_ROOT + space + seed_box.
    AddElementToTree(root, info_strip->root); // Re-parent XML container under the real root.

    // 3) Final layout update over the host's valid coordinate space.
    UpdateUISpace(info_strip->root, info_strip->seed_box);
}

// Draw the info strip (null-guarded so a load failure degrades to no rendering).
void DrawInfoStrip(void)
{
    if (!info_strip)
    {
        return;
    }

    ViewHostSystem_Draw(info_strip);
}

// Destroy the info strip and clear its cached references.
void DestroyInfoStrip(void)
{
    ViewHostSystem *panel = info_strip;
    info_strip = NULL;
    ViewHostSystem_Destroy(panel);

    info_strip_hover_ref = (TargetRef){0};
    info_strip_hover_text[0] = '\0';
    info_strip_selection_text[0] = '\0';

    // Reset the coord shim state so a later re-init starts clean (no stale pixel/label).
    info_strip_rootcoords_text[0] = '\0';
    info_strip_childcoords_text[0] = '\0';
    info_strip_tile_text[0] = '\0';
    info_strip_pointer_in_view = false;
    info_strip_pointer_pixel = (Vector2d){0};
}
