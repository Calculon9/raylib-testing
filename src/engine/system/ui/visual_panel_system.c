/**********************************************************************************************
*
VISUAL PANEL SYSTEM MODULE (implementation)
*
Loads visual_panel.xml (CAMERA, GRAPHICS, STYLES, LOOK and EFFECTS tabs) and mounts it on the visual
viewport (bottom of the left column) through the shared panel builder. The STYLES, LOOK and EFFECTS tabs
(the render style and the effects) are wired by the look editor (look_editor.c), which this panel hands
its bindings, its view host and a refresh each frame.
*
CAMERA: the universe camera's state and the perspective ground view. Editable fields (zoom, yaw, tilt,
distance) are cam.* query/write shims that go through the camera controller, so its smoothing targets
stay in step; the read-only fields (focus, mode, horizon, far limit, visible ground box, pointer ground
point and depth) are text that Visual_RefreshCamera formats each frame, only while the tab is shown.
GRAPHICS: the saved graphics options (system/graphics_settings.h). Window mode, MSAA, VSYNC and render scale chips (clicks wired in C,
highlight from gfx.* bindings), the Min line field,
the FPS cap field (gfx.fps_cap query/write shim) and the restart note, which takes the DANGER role while a restart-only
option is waiting for a restart.
*
Like the utility panel it owns no C-built elements.
*
**********************************************************************************************/
#include "system/ui/visual_panel_system.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "raylib.h" // GetMousePosition (the pointer probe)
#include "camera/camera.h"
#include "math/helpers.h" // DEGREES_PER_RADIAN (the camera's angles are shown in degrees)
#include "system/post_process.h"
#include "system/graphics_settings.h"
#include "system/shaders.h" // Shaders_RecompileAll (RECOMPILE SHADERS)
#include "system/ui/look_editor.h" // The STYLES / LOOK / EFFECTS tabs
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/universe_system.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/viewport_system.h"
#include "ui/ui_constructors.h"
#include "world/world.h"
#include "world/world_internal.h"
#include "world/target_resolver.h" // Target_PickWorldAtPixel (the pointer probe)
#include "world/universe.h"

static ViewHostSystem *visual_panel = NULL;

// ----------------------------------------------------------------------------------------
// CAMERA tab
// ----------------------------------------------------------------------------------------

// Keys carried by the cam.* bindings. The first four are editable numbers; focus and eye are read-only vectors; the
// rest are read-only text.
typedef enum VisualCameraField
{
    VISUAL_CAM_ZOOM,       // rw float: camera zoom (view units per world unit)
    VISUAL_CAM_YAW,        // rw float: camera rotation in degrees
    VISUAL_CAM_TILT,       // rw float: tilt in degrees (0 = flat top-down)
    VISUAL_CAM_DISTANCE,   // rw float: camera distance from the focus, in view units
    VISUAL_CAM_FOCUS,      // ro vector3: the point looked at (x, y, and its height), in universe units
    VISUAL_CAM_EYE,        // ro vector3: where the view is taken from, in universe units
    VISUAL_CAM_MODE,       // ro text: FLAT or PERSPECTIVE
    VISUAL_CAM_HORIZON,    // ro text: where the horizon falls on screen
    VISUAL_CAM_FAR,        // ro text: far culling limit in view units
    VISUAL_CAM_VISIBLE_MIN, // ro text: min corner of the visible ground box (universe units)
    VISUAL_CAM_VISIBLE_MAX, // ro text: max corner of the visible ground box
    VISUAL_CAM_POINTER,    // ro text: ground point under the pointer
    VISUAL_CAM_DEPTH,      // ro text: depth (matrix w) of that point
    VISUAL_CAM_FIELD_COUNT
} VisualCameraField;

static char visual_camera_text[VISUAL_CAM_FIELD_COUNT][48]; // Backing text for the read-only fields
static UIElement *visual_camera_view = NULL;                // The CAMERA view (enabled only while shown)

// Click handlers for the two camera chips: FLAT tilts back to top-down; RESET restores the whole
// camera (focus, zoom, yaw, tilt and distance) to its start-up state.
static void Visual_HandleCameraFlatClick(UIElement *chip)
{
    (void)chip;
    OrbitController_SetTilt(GetUniverseOrbitCameraController(), 0.0f);
}

static void Visual_HandleCameraResetClick(UIElement *chip)
{
    (void)chip;
    OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    OrbitController_FollowTarget(ctrl, ZERO_VECTOR_2D);
    OrbitController_SetZoom(ctrl, 1.0f);
    OrbitController_SetRotation(ctrl, 0.0f);
    OrbitController_SetDistance(ctrl, CAMERA_DEFAULT_DISTANCE);
    OrbitController_SetTilt(ctrl, 0.0f);
}

// The 3D chip was clicked: switch between the 2D view and the 3D view (the same camera, simulation and editing; only how
// the worlds are drawn changes).
static void Visual_HandleCamera3dClick(UIElement *chip)
{
    (void)chip;
    OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    if (ctrl && ctrl->camera)
    {
        ctrl->camera->view_3d = !ctrl->camera->view_3d;
    }
}

// Query for the 3D chip's highlight: 1 while the 3D view is on.
static BindingValue Visual_QueryCamera3d(int key)
{
    (void)key;
    const OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    bool on = ctrl && ctrl->camera && ctrl->camera->view_3d;
    return (BindingValue){ .type = BIND_INT, .as.i = on ? 1 : 0 };
}

// Query for one camera field: the editable numbers are read live from the camera; the read-only fields
// return the text Visual_RefreshCamera last formatted.
static BindingValue Visual_QueryCamera(int key)
{
    const OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    const Camera2d *camera = ctrl ? ctrl->camera : NULL;
    if (!camera)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    switch ((VisualCameraField)key)
    {
    case VISUAL_CAM_ZOOM:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = camera->zoom };
    case VISUAL_CAM_YAW:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = camera->rotation * DEGREES_PER_RADIAN };
    case VISUAL_CAM_TILT:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = camera->tilt * DEGREES_PER_RADIAN };
    case VISUAL_CAM_DISTANCE:
        return (BindingValue){ .type = BIND_FLOAT,
                               .as.f = camera->distance > 0.0f ? camera->distance : CAMERA_DEFAULT_DISTANCE };
    case VISUAL_CAM_FOCUS:
        return (BindingValue){ .type = BIND_VECTOR3D,
                               .as.v3 = {camera->source_focus_coords.x, camera->source_focus_coords.y,
                                         camera->focus_height} };
    case VISUAL_CAM_EYE:
        return (BindingValue){ .type = BIND_VECTOR3D, .as.v3 = Camera_EyePosition(camera) };
    default:
        return (BindingValue){ .type = BIND_STRING, .as.s = visual_camera_text[key] };
    }
}

// Commit path for the editable camera numbers; each goes through the controller (which clamps and
// rebuilds the matrices). A non-number reverts the field.
static bool Visual_WriteCamera(int key, BindingValue value)
{
    OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    if (!ctrl || !ctrl->camera || value.type != BIND_FLOAT || !isfinite(value.as.f))
    {
        return false;
    }
    switch ((VisualCameraField)key)
    {
    case VISUAL_CAM_ZOOM:
        if (value.as.f <= 0.0f)
        {
            return false;
        }
        OrbitController_SetZoom(ctrl, value.as.f);
        return true;
    case VISUAL_CAM_YAW:
        OrbitController_SetRotation(ctrl, value.as.f / DEGREES_PER_RADIAN);
        return true;
    case VISUAL_CAM_TILT:
        OrbitController_SetTilt(ctrl, value.as.f / DEGREES_PER_RADIAN);
        return true;
    case VISUAL_CAM_DISTANCE:
        OrbitController_SetDistance(ctrl, value.as.f);
        return true;
    default:
        return false;
    }
}

// Reformat the read-only camera text. Runs each frame, only while the CAMERA tab is shown, so the
// per-frame cost is a handful of snprintf calls and one matrix inversion.
static void Visual_RefreshCamera(void)
{
    const OrbitCameraController *ctrl = GetUniverseOrbitCameraController();
    const Camera2d *camera = ctrl ? ctrl->camera : NULL;
    if (!camera || !UIElement_IsEnabled(visual_camera_view))
    {
        return;
    }
    char (*t)[48] = visual_camera_text;
    float distance = camera->distance > 0.0f ? camera->distance : CAMERA_DEFAULT_DISTANCE;
    bool tilted = camera->tilt > CAMERA_TILT_EPSILON;

    snprintf(t[VISUAL_CAM_MODE], 48, "%s", tilted ? "PERSPECTIVE" : "FLAT");

    // Horizon: in view space it sits -d / tan(tilt) above the focus, which is the viewport centre. Report
    // it in window pixels, and say when it is outside the game viewport.
    if (!tilted)
    {
        snprintf(t[VISUAL_CAM_HORIZON], 48, "none (flat)");
        snprintf(t[VISUAL_CAM_FAR], 48, "none (flat)");
    }
    else
    {
        float pixels_per_unit = VectorMagnitude_2d(game_viewport.pixel_v);
        float centre_y = 0.5f * (float)(game_viewport.pixel_origin.y + game_viewport.pixel_end.y);
        float horizon_y = centre_y - (distance / tanf(camera->tilt)) * pixels_per_unit;
        if (horizon_y < (float)game_viewport.pixel_origin.y)
        {
            snprintf(t[VISUAL_CAM_HORIZON], 48, "above view (%.0f px)", (double)horizon_y);
        }
        else if (horizon_y > (float)game_viewport.pixel_end.y)
        {
            snprintf(t[VISUAL_CAM_HORIZON], 48, "below view (%.0f px)", (double)horizon_y);
        }
        else
        {
            snprintf(t[VISUAL_CAM_HORIZON], 48, "y = %.0f px", (double)horizon_y);
        }
        snprintf(t[VISUAL_CAM_FAR], 48, "%.1f u", (double)(CAMERA_FAR_DEPTH_RATIO * distance));
    }

    // Visible ground box: the box the culling uses, in universe units.
    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(&G_Universe.root_world.base, &G_Universe.camera);
    CameraViewBox box = GetViewportBoundsInSpace(&game_viewport, world_to_pixel);
    snprintf(t[VISUAL_CAM_VISIBLE_MIN], 48, "%.1f, %.1f", (double)box.origin.x, (double)box.origin.y);
    snprintf(t[VISUAL_CAM_VISIBLE_MAX], 48, "%.1f, %.1f", (double)(box.origin.x + box.dimensions.x),
             (double)(box.origin.y + box.dimensions.y));

    // Pointer probe: the ground point under the pointer and its depth. Pixels above the horizon see no
    // ground (the inverse's w is not positive there); the depth is the reciprocal of that w.
    Vector2 mouse = GetMousePosition();
    Vector2d pixel = {mouse.x, mouse.y};
    if (!ViewportRegion_ContainsPixel(&game_viewport, pixel))
    {
        snprintf(t[VISUAL_CAM_POINTER], 48, "outside view");
        snprintf(t[VISUAL_CAM_DEPTH], 48, "-");
    }
    else
    {
        Matrix3x3 pixel_to_world = MatrixInvert_3x3(world_to_pixel);
        float w = MatrixW_3x3_Vector2d(pixel_to_world, pixel);
        if (MatrixIsProjective(pixel_to_world) && w <= 0.0f)
        {
            snprintf(t[VISUAL_CAM_POINTER], 48, "above horizon");
            snprintf(t[VISUAL_CAM_DEPTH], 48, "-");
        }
        else
        {
            Vector2d ground = TransformCoordinates(pixel_to_world, pixel);
            // A raised 3D world under the pointer shows the point on its own floor plane and the depth of the actual
            // hit (a block's top included); otherwise the ground point and depth, exactly as before.
            PointerPick pick;
            Target_PickWorldAtPixel(&G_Universe, ground, pixel, &pick);
            if (pick.from_ray)
            {
                snprintf(t[VISUAL_CAM_POINTER], 48, "%.2f, %.2f", (double)pick.root_point.x, (double)pick.root_point.y);
                snprintf(t[VISUAL_CAM_DEPTH], 48, "%.2f",
                         (double)Camera_PointDepth(&G_Universe.camera, game_viewport.tunnel.source_to_dest_mtx, pick.hit_point));
            }
            else
            {
                snprintf(t[VISUAL_CAM_POINTER], 48, "%.2f, %.2f", (double)ground.x, (double)ground.y);
                snprintf(t[VISUAL_CAM_DEPTH], 48, "%.2f", MatrixIsProjective(pixel_to_world) ? (double)(1.0f / w) : 1.0);
            }
        }
    }
}

// Acquire the CAMERA tab's elements by id, wire its chips and set the display precision of the numbers.
static void Visual_RegisterCameraElements(UIElement *root)
{
    visual_camera_view = PanelShared_Find(root, "VisualPanel", "camera_view");

    UIElement *flat_chip = PanelShared_Find(root, "VisualPanel", "cam_flat");
    if (flat_chip)
    {
        flat_chip->on_click = Visual_HandleCameraFlatClick;
    }
    UIElement *reset_chip = PanelShared_Find(root, "VisualPanel", "cam_reset");
    if (reset_chip)
    {
        reset_chip->on_click = Visual_HandleCameraResetClick;
    }
    // 3D: the 3D view toggle, lit while the 3D view is on.
    PanelShared_SetupBoundChip(PanelShared_Find(root, "VisualPanel", "cam_3d"), "3D", Visual_HandleCamera3dClick, NULL,
                               Visual_QueryCamera3d, 0);

    static const PanelPrecisionRow number_fields[] = {
        {"cam_zoom", 2}, {"cam_yaw", 1}, {"cam_tilt", 1}, {"cam_distance", 1},
    };
    PanelShared_SetPrecisions(root, "VisualPanel", number_fields, ARRAY_COUNT(number_fields));
}

// ----------------------------------------------------------------------------------------
// GRAPHICS tab
// ----------------------------------------------------------------------------------------

// The restart note and its own (transparent) colours, restored when no restart is pending, plus whether the DANGER
// role was last applied (-1 = never), so the colours only change when the pending state does. The chips need no state:
// their gfx.* bindings read the option and the binding refresh highlights them.
static UIElement *visual_gfx_restart_note = NULL;
static ColourRgba visual_gfx_note_fill;
static ColourRgba visual_gfx_note_border;
static ColourRgba visual_gfx_note_text;
static int visual_gfx_shown_pending = -1;

// Keys carried by the gfx.* chip bindings.
typedef enum VisualGraphicsChip
{
    VISUAL_GFX_MSAA,
    VISUAL_GFX_VSYNC,
    VISUAL_GFX_WINDOW_FIRST, // The window mode chips, one per GraphicsWindowMode (1800X900, 1920X1080, FULL)
} VisualGraphicsChip;

// The window mode each window chip selects (also the chips' click user data), indexed by GraphicsWindowMode.
static const GraphicsWindowMode visual_window_modes[GRAPHICS_WINDOW_MODE_COUNT] = {
    GRAPHICS_WINDOW_1800X900, GRAPHICS_WINDOW_1920X1080, GRAPHICS_WINDOW_FULLSCREEN};

// Query for an option chip's highlight: 1 while the option is on, else 0.
static BindingValue Visual_QueryGraphicsChip(int key)
{
    const GraphicsSettings *settings = GraphicsSettings_Get();
    bool on = false;
    switch ((VisualGraphicsChip)key)
    {
    case VISUAL_GFX_MSAA: on = settings->msaa; break;
    case VISUAL_GFX_VSYNC: on = settings->vsync; break;
    default: // A window mode chip: on while it is the saved mode (the next run's)
        on = (int)settings->window_mode == key - VISUAL_GFX_WINDOW_FIRST;
        break;
    }
    return (BindingValue){ .type = BIND_INT, .as.i = on ? 1 : 0 };
}

// Query / write for the Resolution field (the render scale multiplier). The "safe" field only writes when ENTER is
// pressed; the setter clamps to 0.25 .. 2 and the field re-reads the clamped value.
static BindingValue Visual_QueryRenderScale(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->render_scale };
}

static bool Visual_WriteRenderScale(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetRenderScale(value.as.f);
    return true;
}

// Query / write for the Min line field (pixels). The setter clamps to 1 .. 4 and the field re-reads the clamped value.
static BindingValue Visual_QueryMinLine(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->min_line_width };
}

static bool Visual_WriteMinLine(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetMinLineWidth(value.as.f);
    return true;
}

// Query / write for the Look speed field (play mode's mouse look, times its base rate). The setter clamps to 0.1 .. 5
// and the field re-reads the clamped value.
static BindingValue Visual_QueryLookSpeed(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->look_speed };
}

static bool Visual_WriteLookSpeed(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetLookSpeed(value.as.f);
    return true;
}

// RECOMPILE SHADERS was clicked: recompile every shader from its file (the result goes to the log).
static void Visual_HandleRecompileClick(UIElement *button)
{
    (void)button;
    Shaders_RecompileAll();
}

// A window mode chip was clicked: save the mode it carries (applies on the next run; the restart note says so).
static void Visual_HandleWindowChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        GraphicsSettings_SetWindowMode(*(const GraphicsWindowMode *)chip->interaction_user_data);
    }
}

// Chip clicks: flip the option (the setter applies it if live and saves settings.json).
static void Visual_HandleMsaaChipClick(UIElement *chip)
{
    (void)chip;
    GraphicsSettings_SetMsaa(!GraphicsSettings_Get()->msaa);
}

static void Visual_HandleVsyncChipClick(UIElement *chip)
{
    (void)chip;
    GraphicsSettings_SetVsync(!GraphicsSettings_Get()->vsync);
}

// Query / write for the FPS cap field. The setter clamps (0 = unlimited) and the field re-reads the clamped value.
static BindingValue Visual_QueryFpsCap(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_INT, .as.i = GraphicsSettings_Get()->fps_cap };
}

static bool Visual_WriteFpsCap(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_INT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetFpsCap(value.as.i);
    return true;
}

// Acquire the GRAPHICS tab's elements by id, wire the chip clicks and keep the note's own colours for restoring.
static void Visual_RegisterGraphicsElements(UIElement *root)
{
    UIElement *msaa_chip = PanelShared_Find(root, "VisualPanel", "gfx_msaa");
    if (msaa_chip)
    {
        msaa_chip->on_click = Visual_HandleMsaaChipClick;
    }
    UIElement *vsync_chip = PanelShared_Find(root, "VisualPanel", "gfx_vsync");
    if (vsync_chip)
    {
        vsync_chip->on_click = Visual_HandleVsyncChipClick;
    }
    static const char *window_chip_ids[GRAPHICS_WINDOW_MODE_COUNT] = {"gfx_window_0", "gfx_window_1", "gfx_window_2"};
    for (int i = 0; i < GRAPHICS_WINDOW_MODE_COUNT; i++)
    {
        UIElement *chip = PanelShared_Find(root, "VisualPanel", window_chip_ids[i]);
        if (chip)
        {
            chip->on_click = Visual_HandleWindowChipClick;
            chip->interaction_user_data = (void *)&visual_window_modes[i];
        }
    }
    PanelShared_SetPrecision(PanelShared_Find(root, "VisualPanel", "gfx_render_scale"), 2); // Show 0.75, 1.00
    UIElement *recompile = PanelShared_Find(root, "VisualPanel", "gfx_recompile");
    if (recompile)
    {
        recompile->on_click = Visual_HandleRecompileClick;
    }
    PanelShared_SetPrecision(PanelShared_Find(root, "VisualPanel", "gfx_min_line"), 1);   // Show 1.5, not 2
    PanelShared_SetPrecision(PanelShared_Find(root, "VisualPanel", "gfx_look_speed"), 2); // Show 0.75, not 1
    visual_gfx_restart_note = PanelShared_Find(root, "VisualPanel", "gfx_restart_note");
    if (visual_gfx_restart_note)
    {
        visual_gfx_note_fill = visual_gfx_restart_note->colour_fill;
        visual_gfx_note_border = visual_gfx_restart_note->colour_border;
        visual_gfx_note_text = visual_gfx_restart_note->data.label.font.colour;
    }
    visual_gfx_shown_pending = -1; // Force the note colours to be applied on the next draw.
}

// Show the restart note in DANGER while a restart-only change is pending, in its own colours otherwise. Only re-applied
// when the pending state changes.
static void Visual_RefreshRestartNote(void)
{
    int pending = GraphicsSettings_RestartPending() ? 1 : 0;
    if (pending == visual_gfx_shown_pending || !visual_panel || !visual_gfx_restart_note)
    {
        return;
    }
    visual_gfx_shown_pending = pending;
    if (pending)
    {
        UIElement_ApplyRoleColours(visual_gfx_restart_note, visual_panel->palette, UI_ROLE_DANGER);
    }
    else
    {
        visual_gfx_restart_note->colour_fill = visual_gfx_note_fill;
        visual_gfx_restart_note->colour_border = visual_gfx_note_border;
        visual_gfx_restart_note->data.label.font.colour = visual_gfx_note_text;
    }
}
// ----------------------------------------------------------------------------------------
// Binding resolver and panel lifecycle
// ----------------------------------------------------------------------------------------
// Resolve the panel's binding names ("cam.*" camera fields and "gfx.*" graphics options) to the query /
// write shims above; anything else is unresolved.
static UIBinding Visual_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    static const struct { const char *name; VisualCameraField key; bool writable; BindingValueType type; } camera_sources[] = {
        {"cam.zoom", VISUAL_CAM_ZOOM, true, BIND_FLOAT},
        {"cam.yaw", VISUAL_CAM_YAW, true, BIND_FLOAT},
        {"cam.tilt", VISUAL_CAM_TILT, true, BIND_FLOAT},
        {"cam.distance", VISUAL_CAM_DISTANCE, true, BIND_FLOAT},
        {"cam.focus", VISUAL_CAM_FOCUS, false, BIND_VECTOR3D},
        {"cam.eye", VISUAL_CAM_EYE, false, BIND_VECTOR3D},
        {"cam.mode", VISUAL_CAM_MODE, false, BIND_STRING},
        {"cam.horizon", VISUAL_CAM_HORIZON, false, BIND_STRING},
        {"cam.far", VISUAL_CAM_FAR, false, BIND_STRING},
        {"cam.visible_min", VISUAL_CAM_VISIBLE_MIN, false, BIND_STRING},
        {"cam.visible_max", VISUAL_CAM_VISIBLE_MAX, false, BIND_STRING},
        {"cam.pointer", VISUAL_CAM_POINTER, false, BIND_STRING},
        {"cam.depth", VISUAL_CAM_DEPTH, false, BIND_STRING},
    };
    static const struct { const char *name; int key; BindingQueryFn query; } chip_sources[] = {
        {"gfx.window.0", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_1800X900, Visual_QueryGraphicsChip},
        {"gfx.window.1", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_1920X1080, Visual_QueryGraphicsChip},
        {"gfx.window.2", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_FULLSCREEN, Visual_QueryGraphicsChip},
        {"gfx.msaa", VISUAL_GFX_MSAA, Visual_QueryGraphicsChip},
        {"gfx.vsync", VISUAL_GFX_VSYNC, Visual_QueryGraphicsChip},
    };
    for (size_t i = 0; binding_string && i < ARRAY_COUNT(chip_sources); i++)
    {
        // A chip's highlight: a read-only BIND_INT query (its click is wired in C).
        if (!strcmp(binding_string, chip_sources[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = chip_sources[i].query,
                .query_key = chip_sources[i].key,
                .value_type = BIND_INT,
            };
        }
    }
    if (binding_string && !strcmp(binding_string, "gfx.render_scale"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryRenderScale,
            .value_type = BIND_FLOAT,
            .write = Visual_WriteRenderScale,
        };
    }
    if (binding_string && !strcmp(binding_string, "gfx.min_line"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryMinLine,
            .value_type = BIND_FLOAT,
            .write = Visual_WriteMinLine,
        };
    }
    if (binding_string && !strcmp(binding_string, "gfx.look_speed"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryLookSpeed,
            .value_type = BIND_FLOAT,
            .write = Visual_WriteLookSpeed,
        };
    }
    if (binding_string && !strcmp(binding_string, "gfx.fps_cap"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryFpsCap,
            .value_type = BIND_INT,
            .write = Visual_WriteFpsCap,
        };
    }
    // The STYLES / LOOK / EFFECTS tabs' bindings ("style.*", "fx.*") belong to the look editor.
    UIBinding look = LookEditor_ResolveBinding(binding_string);
    if (look.kind != UI_BIND_SRC_NONE)
    {
        return look;
    }
    if (binding_string)
    {
        for (size_t i = 0; i < ARRAY_COUNT(camera_sources); i++)
        {
            if (!strcmp(binding_string, camera_sources[i].name))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = Visual_QueryCamera,
                    .query_key = (int)camera_sources[i].key,
                    .value_type = camera_sources[i].type,
                    .write = camera_sources[i].writable ? Visual_WriteCamera : NULL,
                    .write_key = (int)camera_sources[i].key,
                };
            }
        }
    }
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// The panel has no command buttons; every action name resolves to none.
static int Visual_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)cmd_string;
    (void)ctx;
    return 0;
}

// Build the Visual panel: load visual_panel.xml and mount it on the visual viewport through the
// shared panel builder, then lay it out over the valid viewport space.
void InitVisualPanel(void)
{
    const PanelMarkupDesc desc = {
        .file = UI_COMPONENTS_DIR "/visual_panel.xml",
        .viewport = &visual_panel_viewport,
        .host_padding = {5.0f, 5.0f},
        .resolve_binding = Visual_ResolveBinding,
        .resolve_command = Visual_ResolveCommand,
        .on_view_selected = ViewHostSystem_HandleViewSelected, // tab clicks
    };
    ViewSelector *selector = NULL;
    UIElement *root = NULL;
    visual_panel = PanelShared_BuildFromMarkup(&desc, &selector, &root);
    if (!visual_panel)
    {
        return;
    }
    Visual_RegisterCameraElements(root);
    Visual_RegisterGraphicsElements(root);
    LookEditor_Register(visual_panel);
    UpdateUISpace(visual_panel->root, visual_panel->seed_box);
}

// Destroy the visual panel and clear its cached element references and text.
void DestroyVisualPanel(void)
{
    ViewHostSystem *panel = visual_panel;
    visual_panel = NULL;
    LookEditor_Reset(); // Before the elements it refers to are freed
    ViewHostSystem_Destroy(panel);

    visual_camera_view = NULL;
    visual_gfx_restart_note = NULL;
    for (int i = 0; i < VISUAL_CAM_FIELD_COUNT; i++)
    {
        visual_camera_text[i][0] = '\0';
    }
}

// Refresh (while shown) the CAMERA readouts and the GRAPHICS restart note, then draw the panel (the chips are bound, so
// the view host's binding refresh highlights them).
void DrawVisualPanel(void)
{
    if (visual_panel)
    {
        Visual_RefreshCamera();
        Visual_RefreshRestartNote();
        LookEditor_Refresh();
        ViewHostSystem_Draw(visual_panel);
    }
}

UIElement *GetVisualPanelRoot(void)
{
    return visual_panel ? visual_panel->root : NULL;
}

ViewHostSystem *GetVisualPanelViewHost(void)
{
    return visual_panel;
}
