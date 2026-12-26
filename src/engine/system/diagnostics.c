#include "system/diagnostics.h"

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "raylib.h"
#include "system/debug_overlay_system.h"
#include "system/universe_system.h"
#include "system/ui_system.h"
#include "system/draw_primitives.h"
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/universe.h"
#include "world/target_resolver.h" // Target_PickWorldAtPixel
#include "entities/entity_registry.h"
#include "system/viewport_system.h"
#include "system/ui/state_manager_system.h"
#include "system/ui/world_manager_system.h"
#include "ui/cfont.h"
#include "ui/text_region.h"

// --- Basis-target machinery (shared by the dashboard and the basis editor) ---

// Identifies a single basis-edit target: the viewport/space whose basis frame is read or mutated.
typedef enum DebugBasisTargetId
{
    DEBUG_BASIS_TARGET_STATE_MANAGER_VIEWPORT = 0,
    DEBUG_BASIS_TARGET_GAME_VIEWPORT,
    DEBUG_BASIS_TARGET_RPANEL_VIEWPORT,
    DEBUG_BASIS_TARGET_UNIVERSE_SPACE,
    DEBUG_BASIS_TARGET_STATE_MANAGER_SPACE,
    DEBUG_BASIS_TARGET_RPANEL_SPACE,
    DEBUG_BASIS_TARGET_COUNT
} DebugBasisTargetId;

// Dispatch table entry: how to read, apply, reset, and name a basis target.
typedef struct DebugBasisTargetOps
{
    Frame2d *(*get_frame_fn)(void);
    bool (*apply_basis_fn)(Basis2d basis);
    void (*reset_fn)(void);
    const char *name;
} DebugBasisTargetOps;

// Frame getters: return a pointer to the live basis frame for each target.
static Frame2d *GetStateManagerViewportFrame(void) { return &state_manager_viewport.frame; }
static Frame2d *GetGameViewportFrame(void) { return &game_viewport.frame; }
static Frame2d *GetRPanelViewportFrame(void) { return &rpanel_viewport.frame; }
static Frame2d *GetUniverseSpaceFrame(void) { return &G_Universe.camera.frame; }

// Basis-apply callbacks: push an edited basis back into the owning subsystem.
static bool ApplyStateManagerViewportBasis(Basis2d basis) { return SetViewportSpaceBasis(VIEWPORT_SPACE_STATE_MANAGER, basis.u, basis.v); }
static bool ApplyGameViewportBasis(Basis2d basis) { return SetViewportSpaceBasis(VIEWPORT_SPACE_GAME, basis.u, basis.v); }
static bool ApplyRPanelViewportBasis(Basis2d basis) { return SetViewportSpaceBasis(VIEWPORT_SPACE_RPANEL, basis.u, basis.v); }
static bool ApplyUniverseSpaceBasis(Basis2d basis)
{
    return SetUniverseCameraBasis(basis);
}
static bool ApplyStateManagerSpaceBasis(Basis2d basis) { return SetStateManagerSpaceBasis(basis.u, basis.v); }
static bool ApplyRPanelSpaceBasis(Basis2d basis) { return SetWorldManagerSpaceBasis(basis.u, basis.v); }

// Reset callbacks: restore the target's basis to its identity/default.
static void ResetStateManagerViewportBasis(void) { ResetViewportSpaceBasis(VIEWPORT_SPACE_STATE_MANAGER); }
static void ResetGameViewportBasis(void) { ResetViewportSpaceBasis(VIEWPORT_SPACE_GAME); }
static void ResetRPanelViewportBasis(void) { ResetViewportSpaceBasis(VIEWPORT_SPACE_RPANEL); }
static void ResetUniverseSpaceBasis(void) { SetUniverseCameraBasis(IDENTITY_BASIS_2D); }

// The shared basis-target registry: single source of truth for both diagnostics halves.
static const DebugBasisTargetOps debug_basis_target_ops[DEBUG_BASIS_TARGET_COUNT] = {
    [DEBUG_BASIS_TARGET_STATE_MANAGER_VIEWPORT] = {
        .get_frame_fn = GetStateManagerViewportFrame,
        .apply_basis_fn = ApplyStateManagerViewportBasis,
        .reset_fn = ResetStateManagerViewportBasis,
        .name = "STATE_MANAGER_VIEWPORT",
    },
    [DEBUG_BASIS_TARGET_GAME_VIEWPORT] = {
        .get_frame_fn = GetGameViewportFrame,
        .apply_basis_fn = ApplyGameViewportBasis,
        .reset_fn = ResetGameViewportBasis,
        .name = "GAME_VIEWPORT",
    },
    [DEBUG_BASIS_TARGET_RPANEL_VIEWPORT] = {
        .get_frame_fn = GetRPanelViewportFrame,
        .apply_basis_fn = ApplyRPanelViewportBasis,
        .reset_fn = ResetRPanelViewportBasis,
        .name = "RPANEL_VIEWPORT",
    },
    [DEBUG_BASIS_TARGET_UNIVERSE_SPACE] = {
        .get_frame_fn = GetUniverseSpaceFrame,
        .apply_basis_fn = ApplyUniverseSpaceBasis,
        .reset_fn = ResetUniverseSpaceBasis,
        .name = "UNIVERSE_SPACE",
    },
    [DEBUG_BASIS_TARGET_STATE_MANAGER_SPACE] = {
        .get_frame_fn = GetStateManagerSpaceFrame,
        .apply_basis_fn = ApplyStateManagerSpaceBasis,
        .reset_fn = ResetStateManagerSpaceBasis,
        .name = "STATE_MGR_SPACE",
    },
    [DEBUG_BASIS_TARGET_RPANEL_SPACE] = {
        .get_frame_fn = GetWorldManagerSpaceFrame,
        .apply_basis_fn = ApplyRPanelSpaceBasis,
        .reset_fn = ResetWorldManagerSpaceBasis,
        .name = "RPANEL_SPACE",
    },
};

// Return the ops entry for a target id, or NULL when the id is out of range.
static const DebugBasisTargetOps *GetDebugBasisTargetOps(DebugBasisTargetId target_id)
{
    if (target_id < DEBUG_BASIS_TARGET_STATE_MANAGER_VIEWPORT || target_id >= DEBUG_BASIS_TARGET_COUNT)
    {
        return NULL;
    }

    return &debug_basis_target_ops[(int)target_id];
}

// Return the live basis frame for a target, or NULL when unavailable.
static Frame2d *GetDebugBasisTargetFrame(DebugBasisTargetId target_id)
{
    const DebugBasisTargetOps *ops = GetDebugBasisTargetOps(target_id);
    if (!ops || !ops->get_frame_fn)
    {
        return NULL;
    }

    return ops->get_frame_fn();
}

// Apply a frame's basis to its target subsystem; returns false on invalid target/frame or apply failure.
static bool ApplyDebugBasisTarget(DebugBasisTargetId target_id, const Frame2d *frame)
{
    if (!frame)
    {
        return false;
    }

    const DebugBasisTargetOps *ops = GetDebugBasisTargetOps(target_id);
    if (!ops || !ops->apply_basis_fn)
    {
        return false;
    }

    return ops->apply_basis_fn(frame->basis);
}

// Reset a target's basis to its default; a no-op for invalid targets.
static void ResetDebugBasisTarget(DebugBasisTargetId target_id)
{
    const DebugBasisTargetOps *ops = GetDebugBasisTargetOps(target_id);
    if (!ops || !ops->reset_fn)
    {
        return;
    }

    ops->reset_fn();
}

// Return a target's display name, or "UNKNOWN" for invalid targets.
static const char *GetDebugBasisTargetName(DebugBasisTargetId target_id)
{
    const DebugBasisTargetOps *ops = GetDebugBasisTargetOps(target_id);
    if (!ops || !ops->name)
    {
        return "UNKNOWN";
    }

    return ops->name;
}

// --- Dashboard snapshot + state ---

// Per-frame universe diagnostics captured for the dashboard's Universe section.
typedef struct UniverseDebugSnapshot
{
    bool valid;
    bool cursor_in_game_viewport;
    bool has_child_local;
    Vector2d pixel;
    Vector2d parent_local;
    Vector2d child_origin_in_parent;
    Vector2d child_local;
    Vector2d viewport_pixel_center;
    Vector2d viewport_local_center;
    float viewport_ppu_u;
    float viewport_ppu_v;
    // Display-only world numbers (registry slot, -1 for none/root); never read back into logic.
    int selected_world_slot;
    int hovered_world_slot;
    int target_world_slot;
    int world_cell_index;
    float camera_zoom;
    float camera_rotation;
    Vector2d camera_focus;
    uint32_t next_entity_id; // Entity registry readout: the id the next created entity receives.
} UniverseDebugSnapshot;

// Dashboard enabled-state, owned here; the facade flips/reads it via Diagnostics_Toggle/IsDashboard.
static bool dashboard_overlay_enabled = false;
// Basis-editor state, owned here and observed by the facade only through the universe-space predicate.
static bool basis_editor_enabled = false;
static bool basis_editor_editing_u = true;
static DebugBasisTargetId basis_editor_target = DEBUG_BASIS_TARGET_STATE_MANAGER_VIEWPORT;
static UniverseDebugSnapshot debug_snapshot = {0};

// Return "ON"/"OFF" for a boolean enabled flag.
static const char *GetOnOffLabel(int enabled)
{
    return enabled ? "ON" : "OFF";
}

// Draw a single dashboard text line at (x, y) in the given colour.
static void DrawDashboardLine(const char *text, int x, int y, ColourRgba color)
{
    Bitmap_Font font = FONT_BASIC_WITH_COLOUR(color);
    DrawTextCustom(text, (Vector2d){(float)x, (float)y}, font.scale, font, color);
}

// Formats and draws a single dashboard row, advancing the row pointer.
static void DrawDashboardRowf(int x, int *row_y, int row_step, ColourRgba color,
                              char *line, size_t line_size, const char *fmt, ...)
{
    if (!row_y || !line || !fmt)
    {
        return;
    }

    va_list args;
    va_start(args, fmt);
    vsnprintf(line, line_size, fmt, args);
    va_end(args);

    DrawDashboardLine(line, x, *row_y, color);
    *row_y += row_step;
}

// Cached basis vectors for each space, resolved once per dashboard frame.
typedef struct DashboardBasisData
{
    Vector2d state_manager_viewport_basis_u;
    Vector2d state_manager_viewport_basis_v;
    Vector2d game_viewport_basis_u;
    Vector2d game_viewport_basis_v;
    Vector2d rpanel_viewport_basis_u;
    Vector2d rpanel_viewport_basis_v;
    Vector2d state_manager_space_basis_u;
    Vector2d state_manager_space_basis_v;
    Vector2d rpanel_space_basis_u;
    Vector2d rpanel_space_basis_v;
} DashboardBasisData;

// Resolve every basis target's current U/V vectors for the dashboard's Basis section.
static DashboardBasisData ResolveDashboardBasisData(void)
{
    DashboardBasisData data = {0};

    Frame2d *state_manager_viewport_frame = GetDebugBasisTargetFrame(DEBUG_BASIS_TARGET_STATE_MANAGER_VIEWPORT);
    Frame2d *game_viewport_frame = GetDebugBasisTargetFrame(DEBUG_BASIS_TARGET_GAME_VIEWPORT);
    Frame2d *rpanel_viewport_frame = GetDebugBasisTargetFrame(DEBUG_BASIS_TARGET_RPANEL_VIEWPORT);
    Frame2d *state_manager_space_frame = GetDebugBasisTargetFrame(DEBUG_BASIS_TARGET_STATE_MANAGER_SPACE);
    Frame2d *rpanel_space_frame = GetDebugBasisTargetFrame(DEBUG_BASIS_TARGET_RPANEL_SPACE);

    data.state_manager_viewport_basis_u = state_manager_viewport_frame ? state_manager_viewport_frame->basis.u : ZERO_VECTOR_2D;
    data.state_manager_viewport_basis_v = state_manager_viewport_frame ? state_manager_viewport_frame->basis.v : ZERO_VECTOR_2D;
    data.game_viewport_basis_u = game_viewport_frame ? game_viewport_frame->basis.u : ZERO_VECTOR_2D;
    data.game_viewport_basis_v = game_viewport_frame ? game_viewport_frame->basis.v : ZERO_VECTOR_2D;
    data.rpanel_viewport_basis_u = rpanel_viewport_frame ? rpanel_viewport_frame->basis.u : ZERO_VECTOR_2D;
    data.rpanel_viewport_basis_v = rpanel_viewport_frame ? rpanel_viewport_frame->basis.v : ZERO_VECTOR_2D;
    data.state_manager_space_basis_u = state_manager_space_frame ? state_manager_space_frame->basis.u : ZERO_VECTOR_2D;
    data.state_manager_space_basis_v = state_manager_space_frame ? state_manager_space_frame->basis.v : ZERO_VECTOR_2D;
    data.rpanel_space_basis_u = rpanel_space_frame ? rpanel_space_frame->basis.u : ZERO_VECTOR_2D;
    data.rpanel_space_basis_v = rpanel_space_frame ? rpanel_space_frame->basis.v : ZERO_VECTOR_2D;

    return data;
}

// Draw the dashboard's Controls section: toggle states and the hotkey legend.
static void DrawDashboardControlsSection(int col_x, int *row_y, int row_step,
                                         ColourRgba accent_color, ColourRgba body_color,
                                         char *line, size_t line_size)
{
    if (!row_y || !line)
    {
        return;
    }

    DrawDashboardLine("Controls", col_x, *row_y, accent_color);
    *row_y += row_step;

    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F11 Dashboard: %s", GetOnOffLabel(dashboard_overlay_enabled));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Shift+F5 Basis editor: %s", GetOnOffLabel(basis_editor_enabled));
    DrawDashboardLine("F5 Recompile shaders", col_x, *row_y, body_color);
    *row_y += row_step;
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F6 Viewport grid: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_VIEWPORT_GRID)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F2 World grid labels: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_WORLD_GRID_LABELS)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F3 UI borders: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_UI_BORDERS)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F4 Universe grid labels: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_UNIVERSE_GRID_LABELS)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F1 Object axes: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_ENTITY_AXES)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "F12 Object hull: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_ENTITY_HULL)));
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Shift+F12 Object AABB: %s", GetOnOffLabel(IsDebugEnabled(DEBUG_ENTITY_AABB)));
    DrawDashboardLine("F7/F8 Logical height   F9/F10 UI scale", col_x, *row_y, body_color);
    *row_y += row_step;
    DrawDashboardLine("TAB Space   U/V Vector   I/J/K/L Nudge", col_x, *row_y, body_color);
    *row_y += row_step;
    DrawDashboardLine("O/P Scale   BACKSPACE Reset", col_x, *row_y, body_color);
    *row_y += row_step;
    DrawDashboardLine("Ctrl+S Save   Ctrl+O Load   Ctrl+Alt+R Save/Load self-check", col_x, *row_y, body_color);
    *row_y += row_step * 2;
}

// Draw the dashboard's Universe section from the current frame's snapshot.
static void DrawDashboardUniverseSection(int col_x, int *row_y, int row_step,
                                         ColourRgba accent_color, ColourRgba body_color,
                                         char *line, size_t line_size)
{
    if (!row_y || !line)
    {
        return;
    }

    DrawDashboardLine("Universe", col_x, *row_y, accent_color);
    *row_y += row_step;

    if (!debug_snapshot.valid)
    {
        DrawDashboardLine("Universe diagnostics unavailable for current frame.", col_x, *row_y, body_color);
        return;
    }

    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Cursor px: (%.1f, %.1f) [%s]", debug_snapshot.pixel.x, debug_snapshot.pixel.y,
                      debug_snapshot.cursor_in_game_viewport ? "in viewport" : "outside viewport");
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Universe coords: (%.3f, %.3f)",
                      debug_snapshot.parent_local.x, debug_snapshot.parent_local.y);
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Context world: %d   Hovered world: %d",
                      debug_snapshot.selected_world_slot, debug_snapshot.hovered_world_slot);

    if (debug_snapshot.has_child_local)
    {
        DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                          "Child local (own frame)[%d]: (%.3f, %.3f)", debug_snapshot.target_world_slot,
                          debug_snapshot.child_local.x, debug_snapshot.child_local.y);
        DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                          "Child origin (in parent): (%.3f, %.3f)",
                          debug_snapshot.child_origin_in_parent.x,
                          debug_snapshot.child_origin_in_parent.y);
        DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                          "Child cell index: %d", debug_snapshot.world_cell_index);
    }
    else
    {
        DrawDashboardLine("Child local: n/a", col_x, *row_y, body_color);
        *row_y += row_step;
    }

    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Camera focus(%.2f, %.2f) zoom=%.3f rot=%.3f",
                      debug_snapshot.camera_focus.x, debug_snapshot.camera_focus.y,
                      debug_snapshot.camera_zoom, debug_snapshot.camera_rotation);
    // Entity registry readout (an entity value, so it lives here rather than in the World Manager).
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Entity registry next id: %u", (unsigned)debug_snapshot.next_entity_id);
}

// Draw the dashboard's Game Viewport + Basis sections from live viewport/basis state.
static void DrawDashboardViewportBasisSection(int col_x, int *row_y, int row_step,
                                              ColourRgba accent_color, ColourRgba body_color,
                                              char *line, size_t line_size,
                                              const DashboardBasisData *basis)
{
    if (!row_y || !line || !basis)
    {
        return;
    }

    DrawDashboardLine("Game Viewport", col_x, *row_y, accent_color);
    *row_y += row_step;

    snprintf(line, line_size, "Global Viewport bounds: (%.1f, %.1f) -> (%.1f, %.1f)",
             game_viewport.local_origin.x, game_viewport.local_origin.y,
             game_viewport.local_end.x, game_viewport.local_end.y);
    DrawDashboardLine(line, col_x, *row_y, body_color);
    *row_y += row_step;
    snprintf(line, line_size, "Pixel bounds: (%.1f, %.1f) -> (%.1f, %.1f)",
             game_viewport.pixel_origin.x, game_viewport.pixel_origin.y,
             game_viewport.pixel_end.x, game_viewport.pixel_end.y);
    DrawDashboardLine(line, col_x, *row_y, body_color);
    *row_y += row_step;
    snprintf(line, line_size, "Region center local(%.2f, %.2f) pixel(%.1f, %.1f)",
             debug_snapshot.viewport_local_center.x, debug_snapshot.viewport_local_center.y,
             debug_snapshot.viewport_pixel_center.x, debug_snapshot.viewport_pixel_center.y);
    DrawDashboardLine(line, col_x, *row_y, body_color);
    *row_y += row_step;
    snprintf(line, line_size, "Px/unit U=%.2f V=%.2f", VectorMagnitude_2d(game_viewport.pixel_u), VectorMagnitude_2d(game_viewport.pixel_v));
    DrawDashboardLine(line, col_x, *row_y, body_color);
    *row_y += row_step;
    snprintf(line, line_size, "Viewport px: %.0f x %.0f",
             game_viewport.pixel_end.x - game_viewport.pixel_origin.x,
             game_viewport.pixel_end.y - game_viewport.pixel_origin.y);
    DrawDashboardLine(line, col_x, *row_y, body_color);
    *row_y += row_step;

    DrawDashboardLine("Basis", col_x, *row_y, accent_color);
    *row_y += row_step;

    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "Editor target: %s.%s",
                      GetDebugBasisTargetName(basis_editor_target),
                      basis_editor_editing_u ? "U" : "V");
    DrawDashboardLine("Viewport Spaces", col_x, *row_y, accent_color);
    *row_y += row_step;
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "STATE_MANAGER_VIEWPORT U(%.2f, %.2f) V(%.2f, %.2f)",
                      basis->state_manager_viewport_basis_u.x, basis->state_manager_viewport_basis_u.y,
                      basis->state_manager_viewport_basis_v.x, basis->state_manager_viewport_basis_v.y);
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "GAME_VIEWPORT   U(%.2f, %.2f) V(%.2f, %.2f)",
                      basis->game_viewport_basis_u.x, basis->game_viewport_basis_u.y,
                      basis->game_viewport_basis_v.x, basis->game_viewport_basis_v.y);
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "RPANEL_VIEWPORT U(%.2f, %.2f) V(%.2f, %.2f)",
                      basis->rpanel_viewport_basis_u.x, basis->rpanel_viewport_basis_u.y,
                      basis->rpanel_viewport_basis_v.x, basis->rpanel_viewport_basis_v.y);
    *row_y += row_step;
    DrawDashboardLine("Universe Space", col_x, *row_y, accent_color);
    *row_y += row_step;
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "UNIVERSE_SPACE  U(%.2f, %.2f) V(%.2f, %.2f)",
                      G_Universe.camera.frame.basis.u.x, G_Universe.camera.frame.basis.u.y,
                      G_Universe.camera.frame.basis.v.x, G_Universe.camera.frame.basis.v.y);
    DrawDashboardLine("Panel Local Spaces", col_x, *row_y, accent_color);
    *row_y += row_step;
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "STATE_MGR_SPACE U(%.2f, %.2f) V(%.2f, %.2f)",
                      basis->state_manager_space_basis_u.x, basis->state_manager_space_basis_u.y,
                      basis->state_manager_space_basis_v.x, basis->state_manager_space_basis_v.y);
    DrawDashboardRowf(col_x, row_y, row_step, body_color, line, line_size,
                      "RPANEL_SPACE U(%.2f, %.2f) V(%.2f, %.2f)",
                      basis->rpanel_space_basis_u.x, basis->rpanel_space_basis_u.y,
                      basis->rpanel_space_basis_v.x, basis->rpanel_space_basis_v.y);
}

// Compose and draw the full-screen debug dashboard from its sections.
static void DrawDebugDashboard(void)
{
    int screen_width = GetScreenWidth();
    int screen_height = GetScreenHeight();
    int panel_x = 16;
    int panel_y = 16;
    int panel_w = screen_width - 32;
    int panel_h = screen_height - 32;
    int col1_x = panel_x + 18;
    int col2_x = panel_x + (panel_w / 2);
    int row_y_left = panel_y + 18;
    int row_y_right = panel_y + 18;
    int row_step = 24;
    // The dashboard is global and draws outside any view host, so it uses the active palette:
    // light ink over the dark translucent overlay, with the warning role for section headings.
    const UIPalette *palette = UIPalette_GetActive();
    ColourRgba title_color = palette->text_on_dark;
    ColourRgba body_color = palette->text_on_dark;
    ColourRgba accent_color = palette->warning;
    DashboardBasisData basis = ResolveDashboardBasisData();

    DrawRectangle(panel_x, panel_y, panel_w, panel_h, ToRaylibColor(palette->overlay_fill));
    DrawRectangleLines(panel_x, panel_y, panel_w, panel_h, ToRaylibColor(palette->text_on_dark));

    DrawDashboardLine("DEBUG DASHBOARD", col1_x, row_y_left, title_color);
    row_y_left += row_step * 2;
    row_y_right += row_step * 2;

    char line[256] = {0};

    DrawDashboardControlsSection(col1_x, &row_y_left, row_step, accent_color, body_color, line, sizeof(line));
    DrawDashboardUniverseSection(col1_x, &row_y_left, row_step, accent_color, body_color, line, sizeof(line));
    DrawDashboardViewportBasisSection(col2_x, &row_y_right, row_step, accent_color, body_color, line, sizeof(line), &basis);
}

// --- Basis editor ---

// Nudge/scale a single basis vector from I/J/K/L and O/P input; returns true when it changed.
static bool HandleBasisVectorMutation(Vector2d *target)
{
    if (!target)
    {
        return false;
    }

    bool mutated = false;
    const float nudge = 0.05f;
    const float scale_down = 1.0f / 1.05f;
    const float scale_up = 1.05f;

    if (IsKeyPressed(KEY_J))
    {
        target->x -= nudge;
        mutated = true;
    }
    if (IsKeyPressed(KEY_L))
    {
        target->x += nudge;
        mutated = true;
    }
    if (IsKeyPressed(KEY_I))
    {
        target->y -= nudge;
        mutated = true;
    }
    if (IsKeyPressed(KEY_K))
    {
        target->y += nudge;
        mutated = true;
    }
    // Ctrl+O is the quick-load hotkey (world_system.c), so it must not also scale the basis.
    if (IsKeyPressed(KEY_O) && !IsKeyDown(KEY_LEFT_CONTROL) && !IsKeyDown(KEY_RIGHT_CONTROL))
    {
        *target = VectorScale_2d(*target, scale_down);
        mutated = true;
    }
    if (IsKeyPressed(KEY_P))
    {
        *target = VectorScale_2d(*target, scale_up);
        mutated = true;
    }

    return mutated;
}

// --- Public API (facade delegates to these) ---

// Flip the debug dashboard's enabled state.
void Diagnostics_ToggleDashboard(void)
{
    dashboard_overlay_enabled = !dashboard_overlay_enabled;
}

// Return true when the debug dashboard is enabled, false otherwise.
bool Diagnostics_IsDashboardEnabled(void)
{
    return dashboard_overlay_enabled;
}

// Draw the full-screen debug dashboard (caller guards on the enabled state).
void Diagnostics_DrawDashboard(void)
{
    DrawDebugDashboard();
}

// Display number for a world id in the dashboard: its registry slot, or -1 for "none".
static int Diagnostics_WorldSlotOrNone(EntityId world_id)
{
    return (world_id != INVALID_ENTITY_ID) ? (int)EntityId_GetSlotIndex(world_id) : -1;
}

// Recompute the universe diagnostics snapshot for the current frame.
void Diagnostics_UpdateSnapshot(void)
{
    debug_snapshot.valid = false;

    if (!dashboard_overlay_enabled)
    {
        return;
    }

    int mouse_x = GetMouseX();
    int mouse_y = GetMouseY();
    Vector2d pixel = {(float)mouse_x, (float)mouse_y};

    bool cursor_in_game_viewport = ViewportRegion_ContainsPixel(&game_viewport, pixel);

    // What is under the pointer: the shared pick (a raised 3D world where it is drawn), so the dashboard agrees with hover.
    Vector2d ground_point = ResolvePixelToWorldFrame(&G_Universe.root_world.base, pixel);
    PointerPick pick;
    Target_PickWorldAtPixel(&G_Universe, ground_point, pixel, &pick);
    Vector2d parent_local = pick.root_point;

    // Context world as the fallback target; the root counts as "no nested world" (INVALID_ENTITY_ID).
    EntityId selected_world_id = UIState_GetContextWorldId();
    if (Universe_IsRootWorldId(&G_Universe, selected_world_id))
    {
        selected_world_id = INVALID_ENTITY_ID;
    }
    EntityId hovered_world_id = Universe_IsRootWorldId(&G_Universe, pick.world_id) ? INVALID_ENTITY_ID : pick.world_id;
    EntityId target_world_id = (hovered_world_id != INVALID_ENTITY_ID) ? hovered_world_id : selected_world_id;

    bool has_child_local = false;
    Vector2d child_origin_in_parent = ZERO_VECTOR_2D;
    Vector2d child_local = ZERO_VECTOR_2D;
    int world_cell_index = -1;

    World *world = (target_world_id != INVALID_ENTITY_ID) ? Universe_GetWorldById(&G_Universe, target_world_id) : NULL;
    if (world)
    {
        has_child_local = true;
        // The hovered world reads from the pick; the selected-world fallback is read at the pointer.
        const bool hovered = (target_world_id == hovered_world_id);
        child_local = hovered ? pick.local_point : ResolvePixelToWorldFrame(world, pixel);

        child_origin_in_parent.x = world->grid_space.space.frame.origin_in_parent.x;// + (world_resolution.x * 0.5f);
        child_origin_in_parent.y = world->grid_space.space.frame.origin_in_parent.y;// + (world_resolution.y * 0.5f);

        // GetIndexFromCoords honours grid_origin (negative growth shifts it) and returns -1 outside the grid.
        world_cell_index = hovered ? pick.cell_index : GetIndexFromCoords(&world->grid_space.space, child_local);
    }

    memset(&debug_snapshot, 0, sizeof(debug_snapshot));
    debug_snapshot.valid = true;
    debug_snapshot.cursor_in_game_viewport = cursor_in_game_viewport;
    debug_snapshot.has_child_local = has_child_local;
    debug_snapshot.pixel = pixel;
    debug_snapshot.parent_local = parent_local;
    debug_snapshot.child_origin_in_parent = child_origin_in_parent;
    debug_snapshot.child_local = child_local;
    debug_snapshot.viewport_pixel_center = ResolveGameViewportPixelCenter();
    debug_snapshot.viewport_local_center = ResolveGameViewportLocalCenter();
    debug_snapshot.viewport_ppu_u = VectorMagnitude_2d(game_viewport.pixel_u);
    debug_snapshot.viewport_ppu_v = VectorMagnitude_2d(game_viewport.pixel_v);
    debug_snapshot.selected_world_slot = Diagnostics_WorldSlotOrNone(selected_world_id);
    debug_snapshot.hovered_world_slot = Diagnostics_WorldSlotOrNone(hovered_world_id);
    debug_snapshot.target_world_slot = Diagnostics_WorldSlotOrNone(target_world_id);
    debug_snapshot.world_cell_index = world_cell_index;
    debug_snapshot.camera_zoom = G_Universe.camera.zoom;
    debug_snapshot.camera_rotation = G_Universe.camera.rotation;
    debug_snapshot.camera_focus = G_Universe.camera.source_focus_coords;
    debug_snapshot.next_entity_id = (uint32_t)EntityRegistry_GetNextId();
}

// Process basis-editor hotkeys; returns true when the active basis target changed this frame.
bool Diagnostics_HandleBasisEditorHotkeys(void)
{
    bool basis_changed = false;

    // Shift+F5 (plain F5 recompiles the shaders).
    if (IsKeyPressed(KEY_F5) && (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)))
    {
        basis_editor_enabled = !basis_editor_enabled;
        LOG_INFO("[Viewport Basis] Editor: %s (TAB=space, U/V=vector, I/J/K/L=xy, O/P=scale, BACKSPACE=reset)\n",
               basis_editor_enabled ? "ON" : "OFF");
    }

    if (!basis_editor_enabled)
    {
        return false;
    }

    if (IsKeyPressed(KEY_TAB))
    {
        basis_editor_target = (DebugBasisTargetId)(((int)basis_editor_target + 1) % DEBUG_BASIS_TARGET_COUNT);
        LOG_INFO("[Basis Editor] Target: %s\n", GetDebugBasisTargetName(basis_editor_target));
    }

    if (IsKeyPressed(KEY_U))
    {
        basis_editor_editing_u = true;
        LOG_INFO("[Viewport Basis] Editing vector: U\n");
    }
    if (IsKeyPressed(KEY_V))
    {
        basis_editor_editing_u = false;
        LOG_INFO("[Viewport Basis] Editing vector: V\n");
    }

    if (IsKeyPressed(KEY_BACKSPACE))
    {
        ResetDebugBasisTarget(basis_editor_target);
        basis_changed = true;
    }
    else
    {
        Frame2d *basis_frame = GetDebugBasisTargetFrame(basis_editor_target);
        if (basis_frame)
        {
            const Basis2d previous_basis = basis_frame->basis;
            Vector2d *target = basis_editor_editing_u ? &basis_frame->basis.u : &basis_frame->basis.v;
            if (HandleBasisVectorMutation(target))
            {
                if (ApplyDebugBasisTarget(basis_editor_target, basis_frame))
                {
                    basis_changed = true;
                }
                else
                {
                    basis_frame->basis = previous_basis;
                    LOG_WARN("[Basis Editor] Failed to apply basis for %s\n",
                           GetDebugBasisTargetName(basis_editor_target));
                }
            }
        }
    }

    if (basis_changed)
    {
        Frame2d *basis_frame = GetDebugBasisTargetFrame(basis_editor_target);
        if (basis_frame)
        {
            LOG_INFO("[Basis Editor] %s U(%.2f, %.2f) V(%.2f, %.2f)\n",
                   GetDebugBasisTargetName(basis_editor_target),
                   basis_frame->basis.u.x, basis_frame->basis.u.y,
                   basis_frame->basis.v.x, basis_frame->basis.v.y);
        }
    }

    return basis_changed;
}

// Return non-zero when the active basis-editor target is universe space, zero otherwise.
int Diagnostics_ActiveBasisTargetIsUniverseSpace(void)
{
    return basis_editor_target == DEBUG_BASIS_TARGET_UNIVERSE_SPACE;
}
