/**********************************************************************************************
*
VISUAL PANEL SYSTEM MODULE (implementation)
*
Loads visual_panel.xml (STYLE, CAMERA and GRAPHICS tabs) and mounts it on the visual viewport (bottom of the
left column) through the shared panel builder.
*
STYLE: one chip per style catalogue entry (filled, wired and bound from C; see Visual_RegisterStyleElements) and three editable
post-process fields bound to the live PostFxParams through postfx.* query/write shims.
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
#include "system/post_process.h"
#include "system/graphics_settings.h"
#include "system/style_catalogue.h"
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

// The style chip slots in the markup (style_0 .. style_16): one per possible catalogue entry. Slot i applies style i;
// visual_style_chip_style[i] == i is its click user data.
#define VISUAL_STYLE_CHIP_COUNT STYLE_CATALOGUE_MAX
static int visual_style_chip_style[VISUAL_STYLE_CHIP_COUNT];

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

// Query for a style chip's highlight (the key is its catalogue index): 1 while it is the live style, which the binding
// refresh shows as ACTIVE, else 0 (INACTIVE).
static BindingValue Visual_QueryStyleChip(int key)
{
    return (BindingValue){ .type = BIND_INT, .as.i = ((int)PostFX_GetStyle() == key) ? 1 : 0 };
}

// A preset chip was clicked: apply the preset it carries (OFF turns the pass off).
static void Visual_HandleStyleChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        GraphicsSettings_SetRenderStyle(*(const int *)chip->interaction_user_data); // Applied and saved
    }
}

// Acquire the STYLE tab's elements by id: fill one chip slot per catalogue style (label, click, highlight binding) and
// hide the rest, and set the float display precision (the loader attaches bindings with precision 0, which would show
// 0.5 as a whole number).
static void Visual_RegisterStyleElements(UIElement *root)
{
    int style_count = StyleCatalogue_Count();
    for (int i = 0; i < VISUAL_STYLE_CHIP_COUNT; i++)
    {
        char chip_id[16];
        snprintf(chip_id, sizeof chip_id, "style_%d", i);
        UIElement *chip = PanelShared_Find(root, "VisualPanel", chip_id);
        visual_style_chip_style[i] = i;
        if (i < style_count)
        {
            PanelShared_SetupBoundChip(chip, StyleCatalogue_Get(i)->label, Visual_HandleStyleChipClick,
                                       &visual_style_chip_style[i], Visual_QueryStyleChip, i);
        }
        SetEnabledState(chip, i < style_count);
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
}

// ----------------------------------------------------------------------------------------
// CAMERA tab
// ----------------------------------------------------------------------------------------

#define VISUAL_RAD_TO_DEG (180.0f / PI)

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
    VISUAL_GFX_SCALE_1,   // Render scale OFF
    VISUAL_GFX_SCALE_2,   // 2x
    VISUAL_GFX_CEL,       // Cel shading effect (STYLE tab, Effects card)
    VISUAL_GFX_BLOOM,     // Bloom effect (STYLE tab, Effects card)
    VISUAL_GFX_WINDOW_FIRST, // The window mode chips, one per GraphicsWindowMode (1800X900, 1920X1080, FULL) ...
    VISUAL_GFX_CRT_FIRST = VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_MODE_COUNT, // ... then one per GraphicsCrtPart
} VisualGraphicsChip;

// The window mode each window chip selects (also the chips' click user data), indexed by GraphicsWindowMode.
static const GraphicsWindowMode visual_window_modes[GRAPHICS_WINDOW_MODE_COUNT] = {
    GRAPHICS_WINDOW_1800X900, GRAPHICS_WINDOW_1920X1080, GRAPHICS_WINDOW_FULLSCREEN};

// The CRT effect each CRT chip toggles (also the chips' click user data), indexed by GraphicsCrtPart.
static const GraphicsCrtPart visual_crt_parts[GRAPHICS_CRT_PART_COUNT] = {
    GRAPHICS_CRT_CURVE, GRAPHICS_CRT_SCANLINES, GRAPHICS_CRT_GRILLE, GRAPHICS_CRT_VIGNETTE};

// The render scale each scale chip selects, indexed from VISUAL_GFX_SCALE_1 (also the chips' click user data).
static const float visual_gfx_scale_values[2] = {1.0f, 2.0f};

// Query for an option chip's highlight: 1 while the option is on (or the scale is the chip's), else 0.
static BindingValue Visual_QueryGraphicsChip(int key)
{
    const GraphicsSettings *settings = GraphicsSettings_Get();
    bool on = false;
    switch ((VisualGraphicsChip)key)
    {
    case VISUAL_GFX_MSAA: on = settings->msaa; break;
    case VISUAL_GFX_VSYNC: on = settings->vsync; break;
    case VISUAL_GFX_CEL: on = settings->cel; break;
    case VISUAL_GFX_BLOOM: on = settings->bloom; break;
    case VISUAL_GFX_SCALE_1:
    case VISUAL_GFX_SCALE_2: on = settings->render_scale == visual_gfx_scale_values[key - VISUAL_GFX_SCALE_1]; break;
    default:
        if (key < VISUAL_GFX_CRT_FIRST) // A window mode chip: on while it is the saved mode (the next run's)
        {
            on = (int)settings->window_mode == key - VISUAL_GFX_WINDOW_FIRST;
            break;
        } on = settings->crt[key - VISUAL_GFX_CRT_FIRST]; break; // A CRT effect chip
    }
    return (BindingValue){ .type = BIND_INT, .as.i = on ? 1 : 0 };
}

// Effect chip clicks: flip the effect (applied at once and saved).
static void Visual_HandleCrtChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        GraphicsCrtPart part = *(const GraphicsCrtPart *)chip->interaction_user_data;
        GraphicsSettings_SetCrtPart(part, !GraphicsSettings_Get()->crt[part]);
    }
}

static void Visual_HandleCelChipClick(UIElement *chip)
{
    (void)chip;
    GraphicsSettings_SetCel(!GraphicsSettings_Get()->cel);
}

static void Visual_HandleBloomChipClick(UIElement *chip)
{
    (void)chip;
    GraphicsSettings_SetBloom(!GraphicsSettings_Get()->bloom);
}

// Query / write for the Bloom strength field. The setter clamps to 0 .. 1 and the field re-reads the clamped value.
static BindingValue Visual_QueryBloomStrength(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->bloom_strength };
}

static bool Visual_WriteBloomStrength(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetBloomStrength(value.as.f);
    return true;
}

// Query / write for the Bloom size field (blur passes). The setter clamps to 1 .. 6 and the field re-reads the value.
static BindingValue Visual_QueryBloomSize(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_INT, .as.i = GraphicsSettings_Get()->bloom_size };
}

static bool Visual_WriteBloomSize(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_INT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetBloomSize(value.as.i);
    return true;
}

// Query / write for the Cel bands field. The setter clamps to 2 .. 8 and the field re-reads the clamped value.
static BindingValue Visual_QueryCelBands(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_INT, .as.i = GraphicsSettings_Get()->cel_bands };
}

static bool Visual_WriteCelBands(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_INT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetCelBands(value.as.i);
    return true;
}

// A render scale chip was clicked: select the scale it carries (applied at once and saved).
static void Visual_HandleScaleChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        GraphicsSettings_SetRenderScale(*(const float *)chip->interaction_user_data);
    }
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
    static const char *scale_chip_ids[2] = {"gfx_scale_1", "gfx_scale_2"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *chip = PanelShared_Find(root, "VisualPanel", scale_chip_ids[i]);
        if (chip)
        {
            chip->on_click = Visual_HandleScaleChipClick;
            chip->interaction_user_data = (void *)&visual_gfx_scale_values[i];
        }
    }
    static const char *crt_chip_ids[GRAPHICS_CRT_PART_COUNT] = {"fx_curve", "fx_scanlines", "fx_grille", "fx_vignette"};
    for (int i = 0; i < GRAPHICS_CRT_PART_COUNT; i++)
    {
        UIElement *crt_chip = PanelShared_Find(root, "VisualPanel", crt_chip_ids[i]);
        if (crt_chip)
        {
            crt_chip->on_click = Visual_HandleCrtChipClick;
            crt_chip->interaction_user_data = (void *)&visual_crt_parts[i];
        }
    }
    UIElement *cel_chip = PanelShared_Find(root, "VisualPanel", "fx_cel");
    if (cel_chip)
    {
        cel_chip->on_click = Visual_HandleCelChipClick;
    }
    UIElement *bloom_chip = PanelShared_Find(root, "VisualPanel", "fx_bloom");
    if (bloom_chip)
    {
        bloom_chip->on_click = Visual_HandleBloomChipClick;
    }
    UIElement *bloom_strength = PanelShared_Find(root, "VisualPanel", "fx_bloom_strength");
    if (bloom_strength && bloom_strength->data.textbox.binding)
    {
        bloom_strength->data.textbox.binding->precision = 2; // Show 0.60
    }
    UIElement *min_line = PanelShared_Find(root, "VisualPanel", "gfx_min_line");
    if (min_line && min_line->data.textbox.binding)
    {
        min_line->data.textbox.binding->precision = 1; // Show 1.5, not 2
    }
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
// Resolve the panel's binding names ("postfx.*" style parameters and preset chips, "cam.*" camera fields and "gfx.*"
// graphics options) to the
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
    static const struct { const char *name; int key; BindingQueryFn query; } chip_sources[] = {
        {"gfx.window.0", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_1800X900, Visual_QueryGraphicsChip},
        {"gfx.window.1", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_1920X1080, Visual_QueryGraphicsChip},
        {"gfx.window.2", VISUAL_GFX_WINDOW_FIRST + GRAPHICS_WINDOW_FULLSCREEN, Visual_QueryGraphicsChip},
        {"gfx.msaa", VISUAL_GFX_MSAA, Visual_QueryGraphicsChip},
        {"gfx.vsync", VISUAL_GFX_VSYNC, Visual_QueryGraphicsChip},
        {"gfx.scale.1", VISUAL_GFX_SCALE_1, Visual_QueryGraphicsChip},
        {"gfx.scale.2", VISUAL_GFX_SCALE_2, Visual_QueryGraphicsChip},
        {"gfx.crt.curve", VISUAL_GFX_CRT_FIRST + GRAPHICS_CRT_CURVE, Visual_QueryGraphicsChip},
        {"gfx.crt.scanlines", VISUAL_GFX_CRT_FIRST + GRAPHICS_CRT_SCANLINES, Visual_QueryGraphicsChip},
        {"gfx.crt.grille", VISUAL_GFX_CRT_FIRST + GRAPHICS_CRT_GRILLE, Visual_QueryGraphicsChip},
        {"gfx.crt.vignette", VISUAL_GFX_CRT_FIRST + GRAPHICS_CRT_VIGNETTE, Visual_QueryGraphicsChip},
        {"gfx.cel", VISUAL_GFX_CEL, Visual_QueryGraphicsChip},
        {"gfx.bloom", VISUAL_GFX_BLOOM, Visual_QueryGraphicsChip},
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
    if (binding_string && !strcmp(binding_string, "gfx.cel_bands"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryCelBands,
            .value_type = BIND_INT,
            .write = Visual_WriteCelBands,
        };
    }
    if (binding_string && !strcmp(binding_string, "gfx.bloom_strength"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryBloomStrength,
            .value_type = BIND_FLOAT,
            .write = Visual_WriteBloomStrength,
        };
    }
    if (binding_string && !strcmp(binding_string, "gfx.bloom_size"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryBloomSize,
            .value_type = BIND_INT,
            .write = Visual_WriteBloomSize,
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
    if (binding_string && !strcmp(binding_string, "gfx.fps_cap"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Visual_QueryFpsCap,
            .value_type = BIND_INT,
            .write = Visual_WriteFpsCap,
        };
    }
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
    Visual_RegisterGraphicsElements(root);
    UpdateUISpace(visual_panel->root, visual_panel->seed_box);
}

// Destroy the visual panel and clear its cached element references and text.
void DestroyVisualPanel(void)
{
    ViewHostSystem *panel = visual_panel;
    visual_panel = NULL;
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
