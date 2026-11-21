/**********************************************************************************************
*
VISUAL PANEL SYSTEM MODULE (implementation)
*
Loads visual_panel.xml (STYLE and CAMERA tabs) and mounts it on the visual viewport (bottom of the
left column) through the shared panel builder.
*
STYLE: three preset chips (OFF / 16-BIT / 8-BIT, wired and highlighted from C) and three editable
post-process fields bound to the live PostFxParams through postfx.* query/write shims.
*
CAMERA: the universe camera's state and the perspective ground view. Editable fields (zoom, yaw, tilt,
distance) are cam.* query/write shims that go through the camera controller, so its smoothing targets
stay in step; the read-only fields (focus, mode, horizon, far limit, visible ground box, pointer ground
point and depth) are text that Visual_RefreshCamera formats each frame, only while the tab is shown.
Like the utility panel it owns no C-built elements.
*
**********************************************************************************************/
#include "system/ui/visual_panel_system.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "raylib.h" // GetMousePosition (the pointer probe)
#include "camera/camera.h"
#include "system/post_process.h"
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

static ViewHostSystem *visual_panel = NULL;

// ----------------------------------------------------------------------------------------
// STYLE tab
// ----------------------------------------------------------------------------------------

// The preset chips (one per preset below), the preset each one applies, and the style whose chip
// colours were last applied (so roles are only re-applied on change).
#define VISUAL_STYLE_CHIP_COUNT 3
static UIElement *visual_style_chip[VISUAL_STYLE_CHIP_COUNT] = {NULL};
static const PostFxStyle visual_style_chip_style[VISUAL_STYLE_CHIP_COUNT] = {
    POSTFX_STYLE_NONE, POSTFX_STYLE_16BIT, POSTFX_STYLE_8BIT};
static int visual_shown_style = -1; // -1 = chip colours never applied yet

// Keys carried by the postfx.* bindings.
typedef enum VisualPostFxField
{
    VISUAL_POSTFX_PIXEL_SIZE,
    VISUAL_POSTFX_LEVELS,
    VISUAL_POSTFX_DITHER,
} VisualPostFxField;

// Query for a post-process parameter (shown in the STYLE tab).
static BindingValue Visual_QueryPostFx(int key)
{
    PostFxParams params = PostFX_GetParams();
    float value = 0.0f;
    switch ((VisualPostFxField)key)
    {
    case VISUAL_POSTFX_PIXEL_SIZE: value = params.pixel_size; break;
    case VISUAL_POSTFX_LEVELS: value = params.colour_levels; break;
    case VISUAL_POSTFX_DITHER: value = params.dither_strength; break;
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = value };
}

// Commit path for the editable post-process fields. The setters clamp to a valid range and the
// field re-reads the clamped value through the query. Typing a value also enables the effect, so an
// edit is visible straight away.
static bool Visual_WritePostFx(int key, BindingValue value)
{
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    switch ((VisualPostFxField)key)
    {
    case VISUAL_POSTFX_PIXEL_SIZE: PostFX_SetPixelSize(value.as.f); break;
    case VISUAL_POSTFX_LEVELS: PostFX_SetColourLevels(value.as.f); break;
    case VISUAL_POSTFX_DITHER: PostFX_SetDitherStrength(value.as.f); break;
    default: return false;
    }
    PostFX_SetEnabled(true);
    return true;
}

// A preset chip was clicked: apply the preset it carries (OFF turns the pass off).
static void Visual_HandleStyleChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        PostFX_SetStyle(*(const PostFxStyle *)chip->interaction_user_data);
    }
}

// Acquire the STYLE tab's elements by id, wire the chip clicks and set the float display precision
// (the loader attaches bindings with precision 0, which would show 0.5 as a whole number).
static void Visual_RegisterStyleElements(UIElement *root)
{
    static const char *chip_ids[VISUAL_STYLE_CHIP_COUNT] = {"style_none", "style_16bit", "style_8bit"};
    for (int i = 0; i < VISUAL_STYLE_CHIP_COUNT; i++)
    {
        visual_style_chip[i] = PanelShared_Find(root, "VisualPanel", chip_ids[i]);
        if (visual_style_chip[i])
        {
            visual_style_chip[i]->on_click = Visual_HandleStyleChipClick;
            visual_style_chip[i]->interaction_user_data = (void *)&visual_style_chip_style[i];
        }
    }

    static const char *field_ids[3] = {"style_pixel", "style_levels", "style_dither"};
    for (int i = 0; i < 3; i++)
    {
        UIElement *field = PanelShared_Find(root, "VisualPanel", field_ids[i]);
        if (field && field->data.textbox.binding)
        {
            field->data.textbox.binding->precision = (i == 2) ? 2 : 1;
        }
    }
    visual_shown_style = -1; // Force the chip colours to be applied on the next draw.
}

// Highlight the chip for the active style (ACTIVE amber) and dim the rest (INACTIVE teal). Custom
// values highlight no chip. Only re-applied when the style changes.
static void Visual_RefreshStyleChips(void)
{
    int style = (int)PostFX_GetStyle();
    if (style == visual_shown_style || !visual_panel)
    {
        return;
    }
    visual_shown_style = style;
    for (int i = 0; i < VISUAL_STYLE_CHIP_COUNT; i++)
    {
        if (visual_style_chip[i])
        {
            UIElement_ApplyRoleColours(visual_style_chip[i], visual_panel->palette,
                                       (int)visual_style_chip_style[i] == style ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE);
        }
    }
}

// ----------------------------------------------------------------------------------------
// CAMERA tab
// ----------------------------------------------------------------------------------------

#define VISUAL_RAD_TO_DEG (180.0f / 3.14159265358979f)

// Keys carried by the cam.* bindings. The first four are editable numbers; the rest are read-only text.
typedef enum VisualCameraField
{
    VISUAL_CAM_ZOOM,       // rw float: camera zoom (view units per world unit)
    VISUAL_CAM_YAW,        // rw float: camera rotation in degrees
    VISUAL_CAM_TILT,       // rw float: tilt in degrees (0 = flat top-down)
    VISUAL_CAM_DISTANCE,   // rw float: camera distance from the focus, in view units
    VISUAL_CAM_FOCUS,      // ro text: focus point in universe units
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
    Controller_SetTilt(GetUniverseCameraController(), 0.0f);
}

static void Visual_HandleCameraResetClick(UIElement *chip)
{
    (void)chip;
    CameraController *ctrl = GetUniverseCameraController();
    Controller_FollowTarget(ctrl, ZERO_VECTOR_2D);
    Controller_SetZoom(ctrl, 1.0f);
    Controller_SetRotation(ctrl, 0.0f);
    Controller_SetDistance(ctrl, CAMERA_DEFAULT_DISTANCE);
    Controller_SetTilt(ctrl, 0.0f);
}

// Query for one camera field: the editable numbers are read live from the camera; the read-only fields
// return the text Visual_RefreshCamera last formatted.
static BindingValue Visual_QueryCamera(int key)
{
    const CameraController *ctrl = GetUniverseCameraController();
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
        return (BindingValue){ .type = BIND_FLOAT, .as.f = camera->rotation * VISUAL_RAD_TO_DEG };
    case VISUAL_CAM_TILT:
        return (BindingValue){ .type = BIND_FLOAT, .as.f = camera->tilt * VISUAL_RAD_TO_DEG };
    case VISUAL_CAM_DISTANCE:
        return (BindingValue){ .type = BIND_FLOAT,
                               .as.f = camera->distance > 0.0f ? camera->distance : CAMERA_DEFAULT_DISTANCE };
    default:
        return (BindingValue){ .type = BIND_STRING, .as.s = visual_camera_text[key] };
    }
}

// Commit path for the editable camera numbers; each goes through the controller (which clamps and
// rebuilds the matrices). A non-number reverts the field.
static bool Visual_WriteCamera(int key, BindingValue value)
{
    CameraController *ctrl = GetUniverseCameraController();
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
        Controller_SetZoom(ctrl, value.as.f);
        return true;
    case VISUAL_CAM_YAW:
        Controller_SetRotation(ctrl, value.as.f / VISUAL_RAD_TO_DEG);
        return true;
    case VISUAL_CAM_TILT:
        Controller_SetTilt(ctrl, value.as.f / VISUAL_RAD_TO_DEG);
        return true;
    case VISUAL_CAM_DISTANCE:
        Controller_SetDistance(ctrl, value.as.f);
        return true;
    default:
        return false;
    }
}

// Reformat the read-only camera text. Runs each frame, only while the CAMERA tab is shown, so the
// per-frame cost is a handful of snprintf calls and one matrix inversion.
static void Visual_RefreshCamera(void)
{
    const CameraController *ctrl = GetUniverseCameraController();
    const Camera2d *camera = ctrl ? ctrl->camera : NULL;
    if (!camera || !UIElement_IsEnabled(visual_camera_view))
    {
        return;
    }
    char (*t)[48] = visual_camera_text;
    float distance = camera->distance > 0.0f ? camera->distance : CAMERA_DEFAULT_DISTANCE;
    bool tilted = camera->tilt > CAMERA_TILT_EPSILON;

    snprintf(t[VISUAL_CAM_FOCUS], 48, "%.2f, %.2f", (double)camera->source_focus_coords.x,
             (double)camera->source_focus_coords.y);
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
    Matrix3x3 world_to_pixel = ResolveWorldToPixelMatrix(&G_Universe.root_world, &G_Universe.camera);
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
            snprintf(t[VISUAL_CAM_POINTER], 48, "%.2f, %.2f", (double)ground.x, (double)ground.y);
            snprintf(t[VISUAL_CAM_DEPTH], 48, "%.2f", MatrixIsProjective(pixel_to_world) ? (double)(1.0f / w) : 1.0);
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

    static const struct { const char *id; int precision; } number_fields[] = {
        {"cam_zoom", 2}, {"cam_yaw", 1}, {"cam_tilt", 1}, {"cam_distance", 1},
    };
    for (size_t i = 0; i < ARRAY_COUNT(number_fields); i++)
    {
        UIElement *field = PanelShared_Find(root, "VisualPanel", number_fields[i].id);
        if (field && field->data.textbox.binding)
        {
            field->data.textbox.binding->precision = number_fields[i].precision;
        }
    }
}

// ----------------------------------------------------------------------------------------
// Binding resolver and panel lifecycle
// ----------------------------------------------------------------------------------------

// Resolve the panel's binding names ("postfx.*" style parameters and "cam.*" camera fields) to the
// query / write shims above; anything else is unresolved.
static UIBinding Visual_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    static const struct { const char *name; VisualPostFxField key; } postfx_sources[] = {
        {"postfx.pixel_size", VISUAL_POSTFX_PIXEL_SIZE},
        {"postfx.levels", VISUAL_POSTFX_LEVELS},
        {"postfx.dither", VISUAL_POSTFX_DITHER},
    };
    static const struct { const char *name; VisualCameraField key; bool writable; } camera_sources[] = {
        {"cam.zoom", VISUAL_CAM_ZOOM, true},
        {"cam.yaw", VISUAL_CAM_YAW, true},
        {"cam.tilt", VISUAL_CAM_TILT, true},
        {"cam.distance", VISUAL_CAM_DISTANCE, true},
        {"cam.focus", VISUAL_CAM_FOCUS, false},
        {"cam.mode", VISUAL_CAM_MODE, false},
        {"cam.horizon", VISUAL_CAM_HORIZON, false},
        {"cam.far", VISUAL_CAM_FAR, false},
        {"cam.visible_min", VISUAL_CAM_VISIBLE_MIN, false},
        {"cam.visible_max", VISUAL_CAM_VISIBLE_MAX, false},
        {"cam.pointer", VISUAL_CAM_POINTER, false},
        {"cam.depth", VISUAL_CAM_DEPTH, false},
    };
    if (binding_string)
    {
        for (size_t i = 0; i < ARRAY_COUNT(postfx_sources); i++)
        {
            if (!strcmp(binding_string, postfx_sources[i].name))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = Visual_QueryPostFx,
                    .query_key = (int)postfx_sources[i].key,
                    .value_type = BIND_FLOAT,
                    .write = Visual_WritePostFx,
                    .write_key = (int)postfx_sources[i].key,
                };
            }
        }
        for (size_t i = 0; i < ARRAY_COUNT(camera_sources); i++)
        {
            if (!strcmp(binding_string, camera_sources[i].name))
            {
                return (UIBinding){
                    .kind = UI_BIND_SRC_QUERY,
                    .query = Visual_QueryCamera,
                    .query_key = (int)camera_sources[i].key,
                    .value_type = camera_sources[i].writable ? BIND_FLOAT : BIND_STRING,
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
    Visual_RegisterStyleElements(root);
    Visual_RegisterCameraElements(root);
    UpdateUISpace(visual_panel->root, visual_panel->seed_box);
}

// Destroy the visual panel and clear its cached element references and text.
void DestroyVisualPanel(void)
{
    ViewHostSystem *panel = visual_panel;
    visual_panel = NULL;
    ViewHostSystem_Destroy(panel);

    for (int i = 0; i < VISUAL_STYLE_CHIP_COUNT; i++)
    {
        visual_style_chip[i] = NULL;
    }
    visual_camera_view = NULL;
    for (int i = 0; i < VISUAL_CAM_FIELD_COUNT; i++)
    {
        visual_camera_text[i][0] = '\0';
    }
}

// Refresh the STYLE chip highlights and (while shown) the CAMERA readouts, then draw the panel.
void DrawVisualPanel(void)
{
    if (visual_panel)
    {
        Visual_RefreshStyleChips();
        Visual_RefreshCamera();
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
