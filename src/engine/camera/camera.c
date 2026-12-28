/**********************************************************************************************
 *
    INCLUDES/DEFINITIONS
 *
 **********************************************************************************************/
#include "common/common.h"
#include "camera/camera.h"
#include "math/affine_space_ops.h"

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------
// static Basis2d BuildSourceBasisFromView(const Camera2d *cam)
// {
//     if (!cam)
//     {
//         return IDENTITY_BASIS_2D;
//     }

//     float source_scale = 1.0f / cam->zoom;
//     float cos_r = cosf(cam->rotation);
//     float sin_r = sinf(cam->rotation);

//     return (Basis2d){
//         .u = {cos_r * source_scale, sin_r * source_scale},
//         .v = {-sin_r * source_scale, cos_r * source_scale}};
// }

// static Matrix3x3 BuildSourceToDestinationMatrix(Frame2d source_frame, Frame2d destination_frame)
// {
//     Matrix3x3 source_to_destination = CalcTransform_FromFrame(source_frame, destination_frame);
//     return MatrixInvert_3x3(source_to_destination);
// }

//----------------------------------------------------------------------------------
// Functions Definition
//----------------------------------------------------------------------------------
// Requires passing the address of the actual frames managed by your Space2d instances
Camera2d CreateCamera2d(Frame2d *source_space_frame, Frame2d *destination_space_frame)
{
    Camera2d camera = {0};
    camera.tunnel.source_frame = source_space_frame;
    camera.tunnel.destination_frame = destination_space_frame;
    camera.distance = CAMERA_DEFAULT_DISTANCE; // tilt stays 0: top-down until the user tilts it

    // Derived baseline logic straight from the frames
    if (source_space_frame)
    {
        float source_scale = VectorMagnitude_2d(source_space_frame->basis.u);

        // Match the direct proportional zoom scale setup used in UpdateCameraFull
        camera.zoom = source_scale > 0.0001f ? source_scale : 1.0f;

        camera.rotation = VectorRadians_2d(source_space_frame->basis.u);
        camera.source_focus_coords = source_space_frame->origin_in_parent;
    }
    else
    {
        camera.zoom = 1.0f;
    }

    // Safely bake initial column-vector matrices using unified pipeline function
    UpdateCameraFull(&camera);

    return camera;
}

void Camera_SetDestinationFrame(Camera2d *cam, Frame2d *destination_space_frame)
{
    if (!cam)
        return;
    Tunnel_SetDestinationFrame(&cam->tunnel, destination_space_frame);
    UpdateCameraFull(cam);
}

void Tunnel_SetDestinationFrame(FrameTunnel *tunnel, Frame2d *destination_space_frame)
{
    if (!tunnel)
        return;
    tunnel->destination_frame = destination_space_frame;
}

void Camera_SetSourceFrame(Camera2d *cam, Frame2d *source_space_frame)
{
    if (!cam || !source_space_frame)
        return;

    // Assign the reference tracking link safely inside the tunnel
    Tunnel_SetSourceFrame(&cam->tunnel, source_space_frame);

    // Avoid circular self-extraction if setting its own internal frame
    // =========================================================================
    if (source_space_frame == &cam->frame)
    {
        // It's already viewing itself! Just rebuild matrices using existing states.
        UpdateCameraFull(cam);
        return;
    }

    // If viewing a completely separate external frame, extract its properties proportionally
    float source_scale = (float)VectorMagnitude_2d(source_space_frame->basis.u);
    if (source_scale > 0.0001f)
    {
        cam->zoom = source_scale;
    }

    cam->rotation = (float)VectorRadians_2d(source_space_frame->basis.u);
    cam->source_focus_coords = source_space_frame->origin_in_parent;

    // Rebake the column-vector matrices
    UpdateCameraFull(cam);
}

void Tunnel_SetSourceFrame(FrameTunnel *tunnel, Frame2d *source_space_frame)
{
    if (!tunnel)
        return;
    tunnel->source_frame = source_space_frame;
}

Basis2d Camera_GetSourceBasis(const Camera2d *cam)
{
    if (!cam || !cam->tunnel.source_frame)
        return IDENTITY_BASIS_2D;
    return cam->tunnel.source_frame->basis;
}

Vector2d Camera_GetBasisScale(const Camera2d *cam)
{
    if (!cam || !cam->tunnel.source_frame || !cam->tunnel.destination_frame)
        return ZERO_VECTOR_2D;
    return Frame_GetBasisScaling(cam->tunnel.source_frame->basis, cam->tunnel.destination_frame->basis);
}

Vector2d Camera_GetSourceOriginInDestination(const Camera2d *cam)
{
    if (!cam)
        return ZERO_VECTOR_2D;
    return (Vector2d){cam->tunnel.source_to_dest_mtx.col3.x, cam->tunnel.source_to_dest_mtx.col3.y};
}

Vector2d Camera_GetDestinationOriginInSource(const Camera2d *cam)
{
    if (!cam)
        return ZERO_VECTOR_2D;
    return (Vector2d){cam->tunnel.dest_to_source_mtx.col3.x, cam->tunnel.dest_to_source_mtx.col3.y};
}

OrbitCameraController CreateOrbitCameraController(Camera2d *camera)
{
    OrbitCameraController ctrl = {0};
    ctrl.camera = camera;
    if (camera)
    {
        ctrl.target_source_focus_coords = camera->source_focus_coords;
        ctrl.target_zoom = camera->zoom;
    }
    else
    {
        ctrl.target_zoom = 1.0f;
    }
    // Set default tuning values for smooth camera control
    ctrl.pan_smoothing = 0.15f;  // px/frame
    ctrl.zoom_smoothing = 0.15f; // px/frame
    ctrl.zoom_speed = 1.1f;
    ctrl.base_pan_speed = 10.0f; // px/frame
    return ctrl;
}

void OrbitController_Pan(OrbitCameraController *cam_ctrl, Vector2d delta, float frame_time)
{
    if (!cam_ctrl)
        return;

    // Rotate the screen-space pan_delta into world-space movement
    Basis2d basis = Basis_BuildFromRotationScale(cam_ctrl->camera->rotation, (Vector2d){1.0f, 1.0f});
    float world_dx = delta.x * basis.u.x - delta.y * basis.u.y;
    float world_dy = delta.x * basis.v.x - delta.y * basis.v.y;

    // Apply the rotated delta
    cam_ctrl->target_source_focus_coords.x += world_dx * frame_time;
    cam_ctrl->target_source_focus_coords.y += world_dy * frame_time;
}

void OrbitController_FollowTarget(OrbitCameraController *ctrl, Vector2d target)
{
    if (!ctrl)
        return;
    ctrl->target_source_focus_coords = target;
}

void OrbitController_Zoom(OrbitCameraController *ctrl, float zoom_factor)
{
    if (!ctrl)
        return;
    ctrl->target_zoom *= zoom_factor;
}

void OrbitController_Rotate(OrbitCameraController *ctrl, float rotation_angle)
{
    if (!ctrl || !ctrl->camera)
        return;
    ctrl->camera->rotation += rotation_angle;
    UpdateCameraFull(ctrl->camera);
}

void OrbitController_Tilt(OrbitCameraController *ctrl, float delta)
{
    if (!ctrl || !ctrl->camera)
        return;
    float tilt = ctrl->camera->tilt + delta;
    ctrl->camera->tilt = fminf(CAMERA_MAX_TILT, fmaxf(0.0f, tilt));
    UpdateCameraFull(ctrl->camera);
}

void OrbitController_SetTilt(OrbitCameraController *ctrl, float tilt_radians)
{
    if (!ctrl || !ctrl->camera || !isfinite(tilt_radians))
        return;
    ctrl->camera->tilt = fminf(CAMERA_MAX_TILT, fmaxf(0.0f, tilt_radians));
    UpdateCameraFull(ctrl->camera);
}

void OrbitController_SetDistance(OrbitCameraController *ctrl, float distance)
{
    if (!ctrl || !ctrl->camera || !isfinite(distance))
        return;
    ctrl->camera->distance = fminf(CAMERA_MAX_DISTANCE, fmaxf(CAMERA_MIN_DISTANCE, distance));
    UpdateCameraFull(ctrl->camera);
}

void OrbitController_SetRotation(OrbitCameraController *ctrl, float rotation_radians)
{
    if (!ctrl || !ctrl->camera || !isfinite(rotation_radians))
        return;
    ctrl->camera->rotation = rotation_radians;
    UpdateCameraFull(ctrl->camera);
}

void OrbitController_SetZoom(OrbitCameraController *ctrl, float zoom)
{
    if (!ctrl || !isfinite(zoom) || zoom <= 0.0f)
        return;
    ctrl->target_zoom = zoom;
}

void OrbitController_Update(OrbitCameraController *ctrl)
{
    if (!ctrl || !ctrl->camera)
        return;
    Camera2d *cam = ctrl->camera;
    if (!cam->tunnel.source_frame || !cam->tunnel.destination_frame)
        return;

    bool state_changed = false;

    // Smoothly interpolate zoom
    float zoom_delta = ctrl->target_zoom - cam->zoom;
    if (fabsf(zoom_delta) > 0.001f)
    {
        cam->zoom += zoom_delta * ctrl->zoom_smoothing;
        state_changed = true;
    }
    else if (cam->zoom != ctrl->target_zoom)
    {
        cam->zoom = ctrl->target_zoom;
        state_changed = true;
    }

    // Smoothly interpolate position
    float dx = ctrl->target_source_focus_coords.x - cam->source_focus_coords.x;
    float dy = ctrl->target_source_focus_coords.y - cam->source_focus_coords.y;
    if (fabsf(dx) > 0.01f || fabsf(dy) > 0.01f)
    {
        cam->source_focus_coords.x += dx * ctrl->pan_smoothing;
        cam->source_focus_coords.y += dy * ctrl->pan_smoothing;
        state_changed = true;
    }
    else if (cam->source_focus_coords.x != ctrl->target_source_focus_coords.x ||
             cam->source_focus_coords.y != ctrl->target_source_focus_coords.y)
    {
        cam->source_focus_coords = ctrl->target_source_focus_coords;
        state_changed = true;
    }

    if (state_changed)
        UpdateCameraFull(cam);
}

void UpdateCameraFull(Camera2d *cam)
{
    if (!cam || !cam->tunnel.source_frame || !cam->tunnel.destination_frame)
        return;

    // Establish frame metrics cleanly. Keep zoom proportional.
    Basis2d basis = Basis_BuildFromRotationScale(cam->rotation, (Vector2d){cam->zoom, cam->zoom});

    // Sync the gameplay tracking variables straight into the source frame struct
    cam->tunnel.source_frame->origin_in_parent = cam->source_focus_coords;
    cam->tunnel.source_frame->basis = basis;

    // Build the Camera View Space Transform Matrix manually
    // This shifts world points so that target_focus coordinates land exactly at (0,0)
    Matrix3x3 M_cam_view;

    // X/Y Basis Columns (Rotation + Scale)
    M_cam_view.col1 = (Vector3d){basis.u.x, basis.u.y, 0.0f};
    M_cam_view.col2 = (Vector3d){basis.v.x, basis.v.y, 0.0f};

    // Translation Column (inverse focus translation projected onto the basis)
    M_cam_view.col3.x = -cam->source_focus_coords.x * basis.u.x - cam->source_focus_coords.y * basis.v.x;
    M_cam_view.col3.y = -cam->source_focus_coords.x * basis.u.y - cam->source_focus_coords.y * basis.v.y;
    M_cam_view.col3.z = 1.0f;

    // Build Viewport Center Matrix
    // Ensures (0,0) from the camera view lands dead-center in the destination
    Vector2d view_center = {
        (cam->tunnel.source_frame->local_max.x - cam->tunnel.source_frame->local_min.x) * 0.5f,
        (cam->tunnel.source_frame->local_max.y - cam->tunnel.source_frame->local_min.y) * 0.5f};

    Matrix3x3 M_view_center;
    M_view_center.col1 = (Vector3d){1.0f, 0.0f, 0.0f};
    M_view_center.col2 = (Vector3d){0.0f, 1.0f, 0.0f};
    M_view_center.col3 = (Vector3d){view_center.x, view_center.y, 1.0f};

    // Perspective ground view. In view space (focus at the origin, +y toward the screen bottom) a
    // camera pitched `tilt` away from straight-down, `distance` d from the focus, sends a ground
    // point (X, Y) to  (X, cos(tilt) * Y) / (1 - sin(tilt) * Y / d).  As a 3x3 matrix:
    //     | 1       0            0 |
    //     | 0   cos(tilt)        0 |
    //     | 0  -sin(tilt)/d      1 |
    // The focus point keeps scale 1 (so zoom means what it always did), ground further up the screen
    // shrinks toward a horizon at y = -d / tan(tilt), and tilt = 0 is the identity (flat top-down).
    // The bottom row is what makes the product projective; TransformCoordinates does the divide.
    //
    // A focus raised above the ground (focus_height H, the eye camera's) puts the ground at view height Z = -H * zoom
    // instead of 0. The same projection (see Camera_GetHeightColumn) then sends a ground point to
    // (X, Y cos(tilt) + Hz sin(tilt)) / (1 - Y sin(tilt) / d + Hz cos(tilt) / d) with Hz = H * zoom, which is still one
    // projective 3x3 (the third column gains the constant terms), so the ground mapping always matches the 3D view.
    Matrix3x3 M_persp = IDENTITY_MATRIX_3x3;
    if (cam->tilt > CAMERA_TILT_EPSILON)
    {
        float d = cam->distance > 0.0f ? cam->distance : CAMERA_DEFAULT_DISTANCE;
        float raised = cam->focus_height * cam->zoom;
        M_persp.col2 = (Vector3d){0.0f, cosf(cam->tilt), -sinf(cam->tilt) / d};
        M_persp.col3 = (Vector3d){0.0f, raised * sinf(cam->tilt), 1.0f + (raised * cosf(cam->tilt) / d)};
    }

    // Combine and invert. The viewport-centre translation is applied after the perspective, so the
    // focus stays at the centre of the view.
    Matrix3x3 M_persp_view = MatrixMultiply_3x3_3x3(M_persp, M_cam_view);
    cam->tunnel.source_to_dest_mtx = MatrixMultiply_3x3_3x3(M_view_center, M_persp_view);
    cam->tunnel.dest_to_source_mtx = MatrixInvert_3x3(cam->tunnel.source_to_dest_mtx);

    // Combine: M_total = M_view_center * M_cam_view
    // Vectors are transformed right-to-left: v_pixel = M_view_center * (M_cam_view * v_world)
    // cam->tunnel.source_to_dest_mtx = M_cam_view;
    // cam->tunnel.source_to_dest_mtx = MatrixMultiply_3x3_3x3(M_view_center, M_cam_view);
    // cam->tunnel.dest_to_source_mtx = MatrixInvert_3x3(cam->tunnel.source_to_dest_mtx);
}

Vector3d Camera_GetHeightColumn(const Camera2d *cam, Matrix3x3 viewport_to_pixel)
{
    if (!cam || !cam->tunnel.source_frame || cam->tilt <= CAMERA_TILT_EPSILON)
    {
        return (Vector3d){0.0f, 0.0f, 0.0f};
    }

    float distance = cam->distance > 0.0f ? cam->distance : CAMERA_DEFAULT_DISTANCE;
    // One view unit of height, in view space (see the header comment).
    Vector3d raise = {0.0f, -sinf(cam->tilt), -cosf(cam->tilt) / distance};

    // Same viewport-centre translation UpdateCameraFull applies, acting on a homogeneous vector.
    Vector2d view_center = {
        (cam->tunnel.source_frame->local_max.x - cam->tunnel.source_frame->local_min.x) * 0.5f,
        (cam->tunnel.source_frame->local_max.y - cam->tunnel.source_frame->local_min.y) * 0.5f};
    Vector3d centred = {raise.x + view_center.x * raise.z, raise.y + view_center.y * raise.z, raise.z};

    // Then the viewport's own matrix (a 3x3 times a homogeneous vector).
    return (Vector3d){
        (viewport_to_pixel.col1.x * centred.x) + (viewport_to_pixel.col2.x * centred.y) + (viewport_to_pixel.col3.x * centred.z),
        (viewport_to_pixel.col1.y * centred.x) + (viewport_to_pixel.col2.y * centred.y) + (viewport_to_pixel.col3.y * centred.z),
        (viewport_to_pixel.col1.z * centred.x) + (viewport_to_pixel.col2.z * centred.y) + (viewport_to_pixel.col3.z * centred.z)};
}

// ---- The same camera in 3D ------------------------------------------------------------------------------------------

// Half the camera's view size in view units (the viewport centre UpdateCameraFull uses is this from the view's origin).
static Vector2d Camera_ViewHalfSize(const Camera2d *cam)
{
    return (Vector2d){(cam->tunnel.source_frame->local_max.x - cam->tunnel.source_frame->local_min.x) * 0.5f,
                      (cam->tunnel.source_frame->local_max.y - cam->tunnel.source_frame->local_min.y) * 0.5f};
}

float Camera_FarDepthRatio(const Camera2d *cam)
{
    return (cam && cam->far_ratio > 0.0f) ? cam->far_ratio : CAMERA_FAR_DEPTH_RATIO;
}

Vector2d Camera_Heading(const Camera2d *cam)
{
    if (!cam)
    {
        return (Vector2d){0.0f, 1.0f};
    }
    // "Up the screen" is view (0, -1) (view y grows down the screen); view X, Y are [u v] * (p - focus), so the source
    // direction is the inverse of that 2x2 applied to (0, -1), made unit length (the zoom drops out).
    Basis2d basis = Basis_BuildFromRotationScale(cam->rotation, (Vector2d){1.0f, 1.0f});
    float det = (basis.u.x * basis.v.y) - (basis.v.x * basis.u.y);
    if (fabsf(det) < 1e-12f)
    {
        return (Vector2d){0.0f, 1.0f};
    }
    Vector2d heading = {basis.v.x / det, -basis.u.x / det}; // Inverse * (0, -1): (-v.x * -1, u.x * -1) / det
    float length = sqrtf((heading.x * heading.x) + (heading.y * heading.y));
    return (Vector2d){heading.x / length, heading.y / length};
}

Vector3d Camera_EyePosition(const Camera2d *cam)
{
    if (!cam || !(cam->zoom > 0.0f))
    {
        return ZERO_VECTOR_3D;
    }
    // The distance is in view units; a view unit is 1 / zoom source units (Camera_PlaceEye sets zoom = distance / the
    // focus's distance ahead of the eye, so this gives that distance back).
    const float distance = (cam->distance > 0.0f ? cam->distance : CAMERA_DEFAULT_DISTANCE) / cam->zoom;
    const Vector3d focus = {cam->source_focus_coords.x, cam->source_focus_coords.y, cam->focus_height};
    return VectorDiff_3d(focus, VectorScale_3d(Camera_LookDirection(cam), distance));
}
Vector3d Camera_LookDirection(const Camera2d *cam)
{
    if (!cam || cam->tilt <= CAMERA_TILT_EPSILON)
    {
        return (Vector3d){0.0f, 0.0f, -1.0f};
    }
    // The eye sits at view (0, d sin(tilt), d cos(tilt)) from the focus, so it looks along view (0, -sin, -cos): the
    // heading by sin(tilt) across and down by cos(tilt).
    Vector2d heading = Camera_Heading(cam);
    float s = sinf(cam->tilt);
    return (Vector3d){heading.x * s, heading.y * s, -cosf(cam->tilt)};
}

void Camera_PlaceEye(Camera2d *cam, Vector3d eye, float rotation, float tilt, float fov, float focus_distance)
{
    if (!cam || !cam->tunnel.source_frame || !isfinite(tilt) || !isfinite(rotation) || !(fov > 0.0f) ||
        !(focus_distance > 0.0f))
    {
        return;
    }
    cam->rotation = rotation;
    cam->tilt = fminf(CAMERA_EYE_MAX_TILT, fmaxf(CAMERA_TILT_EPSILON * 2.0f, tilt));
    // The pinhole distance (view units) that gives the field of view over the view's half width, and the zoom that
    // makes it `focus_distance` source units (a view unit is 1 / zoom source units).
    Vector2d half = Camera_ViewHalfSize(cam);
    float d = half.x / tanf(fov * 0.5f);
    cam->distance = d;
    cam->zoom = d / focus_distance;
    // The focus straight ahead of the eye, at its own height.
    Vector3d look = Camera_LookDirection(cam);
    cam->source_focus_coords = (Vector2d){eye.x + (look.x * focus_distance), eye.y + (look.y * focus_distance)};
    cam->focus_height = eye.z + (look.z * focus_distance);
    UpdateCameraFull(cam);
}

Matrix4x4 Camera_ViewProjection(const Camera2d *cam)
{
    if (!cam || !cam->tunnel.source_frame)
    {
        return IDENTITY_MATRIX_4x4;
    }

    // View transform, exactly as UpdateCameraFull builds it for the ground: rotate and zoom about the focus, so view
    // X, Y are basis * (p - focus); heights are zoomed the same way (one source unit of height is `zoom` view units,
    // as ResolveWorldHeightColumn scales the height column), measured from the focus height.
    Basis2d basis = Basis_BuildFromRotationScale(cam->rotation, (Vector2d){cam->zoom, cam->zoom});
    Vector2d focus = cam->source_focus_coords;
    Matrix4x4 view = {
        (Vector4d){basis.u.x, basis.u.y, 0.0f, 0.0f},
        (Vector4d){basis.v.x, basis.v.y, 0.0f, 0.0f},
        (Vector4d){0.0f, 0.0f, cam->zoom, 0.0f},
        (Vector4d){-focus.x * basis.u.x - focus.y * basis.v.x, -focus.x * basis.u.y - focus.y * basis.v.y,
                   -cam->focus_height * cam->zoom, 1.0f}};

    // Projection. The 2D view sends view (X, Y, Z) to (X, Y cos t - Z sin t) / w with w = 1 - (Y sin t + Z cos t) / d,
    // then adds the view centre (Camera_GetHeightColumn). Here the same numerators are scaled to -1 .. 1 by the view's
    // half size, with y flipped (screen y grows downward, clip y upward), and the same w. Depth: w is the point's depth
    // from the camera in units of d, so with D = d * w, depth -1 .. 1 over D = n .. f is z / w = a + b / D, i.e.
    // z = a * w + b / d.
    float d = cam->distance > 0.0f ? cam->distance : CAMERA_DEFAULT_DISTANCE;
    float n = CAMERA_NEAR_DEPTH_RATIO * d;
    float f = Camera_FarDepthRatio(cam) * d;
    Vector2d half = Camera_ViewHalfSize(cam);
    Matrix4x4 projection;
    if (cam->tilt > CAMERA_TILT_EPSILON)
    {
        float c = cosf(cam->tilt);
        float s = sinf(cam->tilt);
        float a = (f + n) / (f - n);
        float b = -2.0f * n * f / (f - n);
        // Rows, written as columns: x_clip = X / half.x; y_clip = -(Y c - Z s) / half.y; z_clip = a * w + b / d;
        // w_clip = 1 - (Y s + Z c) / d.
        projection = (Matrix4x4){(Vector4d){1.0f / half.x, 0.0f, 0.0f, 0.0f},
                                 (Vector4d){0.0f, -c / half.y, -a * s / d, -s / d},
                                 (Vector4d){0.0f, s / half.y, -a * c / d, -c / d},
                                 (Vector4d){0.0f, 0.0f, a + b / d, 1.0f}};
    }
    else
    {
        // Flat: orthographic top-down, as the 2D view (height moves nothing on screen). The camera sits d above the
        // focus, so a point's depth is D = d - Z, mapped linearly to -1 .. 1 over n .. f.
        projection = (Matrix4x4){(Vector4d){1.0f / half.x, 0.0f, 0.0f, 0.0f},
                                 (Vector4d){0.0f, -1.0f / half.y, 0.0f, 0.0f},
                                 (Vector4d){0.0f, 0.0f, -2.0f / (f - n), 0.0f},
                                 (Vector4d){0.0f, 0.0f, 2.0f * (d - n) / (f - n) - 1.0f, 1.0f}};
    }
    return Matrix4x4_Multiply(projection, view);
}

Matrix4x4 Camera_PixelProjection(const Camera2d *cam, Matrix3x3 viewport_to_pixel)
{
    if (!cam || !cam->tunnel.source_frame)
    {
        return IDENTITY_MATRIX_4x4;
    }
    // Clip (x, y, z, w) to the homogeneous view point (half.x * (w + x), half.y * (w - y)) (the inverse of the scaling
    // in Camera_ViewProjection, y flipped back to screen-down), then the viewport's affine matrix, still homogeneous so
    // the GPU divides by w once. Depth and w pass through.
    Vector2d half = Camera_ViewHalfSize(cam);
    Matrix4x4 clip_to_view = {(Vector4d){half.x, 0.0f, 0.0f, 0.0f}, (Vector4d){0.0f, -half.y, 0.0f, 0.0f},
                              (Vector4d){0.0f, 0.0f, 1.0f, 0.0f}, (Vector4d){half.x, half.y, 0.0f, 1.0f}};
    const Matrix3x3 *v = &viewport_to_pixel;
    Matrix4x4 view_to_pixel = {(Vector4d){v->col1.x, v->col1.y, 0.0f, 0.0f}, (Vector4d){v->col2.x, v->col2.y, 0.0f, 0.0f},
                               (Vector4d){0.0f, 0.0f, 1.0f, 0.0f}, (Vector4d){v->col3.x, v->col3.y, 0.0f, 1.0f}};
    return Matrix4x4_Multiply(view_to_pixel, Matrix4x4_Multiply(clip_to_view, Camera_ViewProjection(cam)));
}

Vector2d Camera_ProjectPoint3d(const Camera2d *cam, Vector3d point, Matrix3x3 viewport_to_pixel, bool *out_in_front)
{
    float w = 0.0f;
    Vector3d ndc = Matrix4x4_TransformPoint(Camera_ViewProjection(cam), point, &w);
    if (out_in_front)
    {
        *out_in_front = w > 0.0f;
    }
    if (!cam || !cam->tunnel.source_frame)
    {
        return ZERO_VECTOR_2D;
    }
    // Clip -1 .. 1 back to view units around the view centre (y flipped back to screen-down), then to pixels.
    Vector2d half = Camera_ViewHalfSize(cam);
    Vector2d view_point = {half.x + ndc.x * half.x, half.y - ndc.y * half.y};
    return TransformCoordinates(viewport_to_pixel, view_point);
}

bool Camera_TryScreenRay(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport, Ray3d *out)
{
    Matrix4x4 inverse;
    if (!out || !cam || !cam->tunnel.source_frame || !Matrix4x4_Invert(Camera_ViewProjection(cam), &inverse))
    {
        return false;
    }
    // The pixel in clip coordinates, then unprojected at the near and far depths; the ray joins the two points.
    Vector2d half = Camera_ViewHalfSize(cam);
    Vector2d view_point = TransformCoordinates(pixel_to_viewport, pixel);
    float x = (view_point.x - half.x) / half.x;
    float y = (half.y - view_point.y) / half.y;
    Vector3d near_point = Matrix4x4_TransformPoint(inverse, (Vector3d){x, y, -1.0f}, NULL);
    Vector3d far_point = Matrix4x4_TransformPoint(inverse, (Vector3d){x, y, 1.0f}, NULL);
    out->origin = near_point;
    out->direction = VectorNormalize_3d(VectorDiff_3d(far_point, near_point));
    return true;
}
Ray3d Camera_ScreenRay(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport)
{
    // Callers that cannot handle failure get the straight-down fake ray, as before Camera_TryScreenRay existed.
    Ray3d ray = {ZERO_VECTOR_3D, (Vector3d){0.0f, 0.0f, -1.0f}};
    Camera_TryScreenRay(cam, pixel, pixel_to_viewport, &ray);
    return ray;
}
bool Camera_IsTilted3dView(const Camera2d *cam)
{
    return cam && cam->view_3d && cam->tilt > CAMERA_TILT_EPSILON;
}
bool Camera_PixelToPlanePoint(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport, float z, Vector2d *out)
{
    // The screen ray against the horizontal plane at height z. Every failure (no ray, parallel, behind, non-finite)
    // leaves `out` untouched so the caller keeps its own fallback.
    Ray3d ray;
    float t = 0.0f;
    if (!out || !Camera_TryScreenRay(cam, pixel, pixel_to_viewport, &ray) ||
        !Ray3d_IntersectPlane(ray, (Plane3d){(Vector3d){0.0f, 0.0f, 1.0f}, z}, &t) || !isfinite(t))
    {
        return false;
    }
    Vector3d hit = Ray3d_PointAt(ray, t);
    if (!isfinite(hit.x) || !isfinite(hit.y))
    {
        return false;
    }
    *out = (Vector2d){hit.x, hit.y};
    return true;
}

// The pixel the 2D path puts source point (x, y) at height h on: the ground mapping plus h * zoom height columns, then
// the homogeneous divide. *out_w receives the divide's w (<= 0: behind the camera).
static Vector2d Camera_ProjectPoint2d(const Camera2d *cam, Matrix3x3 viewport_to_pixel, Vector3d point, float *out_w)
{
    Matrix3x3 m = MatrixMultiply_3x3_3x3(viewport_to_pixel, cam->tunnel.source_to_dest_mtx);
    Vector3d column = Camera_GetHeightColumn(cam, viewport_to_pixel);
    float h = point.z * cam->zoom;
    float hx = m.col1.x * point.x + m.col2.x * point.y + m.col3.x + h * column.x;
    float hy = m.col1.y * point.x + m.col2.y * point.y + m.col3.y + h * column.y;
    float hw = m.col1.z * point.x + m.col2.z * point.y + m.col3.z + h * column.z;
    *out_w = hw;
    return (fabsf(hw) > 1e-8f) ? (Vector2d){hx / hw, hy / hw} : (Vector2d){hx, hy};
}

float Camera_PointDepth(const Camera2d *cam, Matrix3x3 viewport_to_pixel, Vector3d point)
{
    // The 2D path's homogeneous divide w for the point; at height 0 this is the ground depth the Depth probe showed.
    float w = 0.0f;
    if (!cam || !cam->tunnel.source_frame)
    {
        return 0.0f;
    }
    Camera_ProjectPoint2d(cam, viewport_to_pixel, point, &w);
    return w;
}
float Camera_VerifyProjection(const Camera2d *cam, Matrix3x3 viewport_to_pixel)
{
    if (!cam || !cam->tunnel.source_frame)
    {
        return 0.0f;
    }
    // A private copy whose matrices UpdateCameraFull can rebuild without touching the real camera's frame.
    Camera2d probe = *cam;
    Frame2d probe_frame = *cam->tunnel.source_frame;
    probe.tunnel.source_frame = &probe_frame;
    probe.focus_height = 0.0f; // The 2D path measures heights from the ground
    Matrix3x3 pixel_to_viewport = MatrixInvert_3x3(viewport_to_pixel);

    static const float tilts[] = {0.0f, 0.3f, 0.8f, 1.2f, CAMERA_MAX_TILT};
    static const float yaws[] = {0.0f, 0.7f, -2.1f};
    static const float distances[] = {CAMERA_MIN_DISTANCE * 3.0f, CAMERA_DEFAULT_DISTANCE, 80.0f};
    static const float heights[] = {0.0f, 0.5f, 2.0f};
    float worst_pixel = 0.0f;
    float worst_ground = 0.0f;
    int samples = 0;
    for (size_t ti = 0; ti < sizeof tilts / sizeof tilts[0]; ti++)
    {
        for (size_t yi = 0; yi < sizeof yaws / sizeof yaws[0]; yi++)
        {
            for (size_t di = 0; di < sizeof distances / sizeof distances[0]; di++)
            {
                probe.tilt = tilts[ti];
                probe.rotation = yaws[yi];
                probe.distance = distances[di];
                UpdateCameraFull(&probe);
                // Sample a grid around the focus within the view (in source units: view half size over zoom).
                Vector2d half = Camera_ViewHalfSize(&probe);
                float zoom = probe.zoom > 0.0f ? probe.zoom : 1.0f;
                for (int gx = -2; gx <= 2; gx++)
                {
                    for (int gy = -2; gy <= 2; gy++)
                    {
                        for (size_t hi = 0; hi < sizeof heights / sizeof heights[0]; hi++)
                        {
                            Vector3d point = {probe.source_focus_coords.x + gx * 0.3f * half.x / zoom,
                                              probe.source_focus_coords.y + gy * 0.3f * half.y / zoom, heights[hi]};
                            float w2 = 0.0f;
                            bool in_front = false;
                            Vector2d expected = Camera_ProjectPoint2d(&probe, viewport_to_pixel, point, &w2);
                            Vector2d actual = Camera_ProjectPoint3d(&probe, point, viewport_to_pixel, &in_front);
                            if (w2 < 0.05f || !in_front)
                            {
                                continue; // Near or behind the camera: neither path is meaningful there
                            }
                            samples++;
                            worst_pixel = fmaxf(worst_pixel, VectorMagnitude_2d(VectorDiff_2d(expected, actual)));
                            // The pixel projection (what the 3D renderer draws with) must land on the same pixel.
                            Vector3d pixel = Matrix4x4_TransformPoint(
                                Camera_PixelProjection(&probe, viewport_to_pixel), point, NULL);
                            worst_pixel = fmaxf(worst_pixel, hypotf(pixel.x - expected.x, pixel.y - expected.y));
                            // A ground point's pixel, cast back as a ray, must meet the ground where it started.
                            float t = 0.0f;
                            Ray3d ray = Camera_ScreenRay(&probe, expected, pixel_to_viewport);
                            if (heights[hi] == 0.0f && Ray3d_IntersectPlane(ray, GROUND_PLANE_3D, &t))
                            {
                                Vector3d hit = Ray3d_PointAt(ray, t);
                                worst_ground = fmaxf(worst_ground, hypotf(hit.x - point.x, hit.y - point.y));
                            }
                        }
                    }
                }
            }
        }
    }
    LOG_INFO("CAMERA 3D: projection matches the ground mapping to %.4f px, screen rays to %.5f units (%d samples)\n",
             worst_pixel, worst_ground, samples);
    return worst_pixel;
}

// This function calculates the camera's view box in coordinates based on the provided transformation.
// The viewport region constrains the area of interest, and the transformation matrix maps camera coordinates to pixel coordinates. The function returns a CameraViewBox struct containing the origin and dimensions of the camera's view in source space.
static CameraViewBox ViewportBoundsWithin(const ViewportRegion *viewport, Matrix3x3 space_to_pixel_mtx, float far_ratio);

CameraViewBox GetCameraView(Camera2d *cam, ViewportRegion viewport, Matrix3x3 M_cam_to_pixel)
{
    // The view box is determined by the viewport rectangle and the space-to-pixel matrix; the camera adds only how far
    // it reaches (its far ratio, so the eye camera's long view keeps its ground).
    return ViewportBoundsWithin(&viewport, M_cam_to_pixel, Camera_FarDepthRatio(cam));
}

// Compute the axis-aligned box, in the source space of space_to_pixel_mtx, that covers a
// viewport's pixel rectangle. The four pixel corners are mapped back through the inverse matrix
// and enclosed in a tight AABB, so the result stays conservative under rotated or sheared bases.
// Callers use it to skip cells and entities that cannot be seen. If the matrix is not invertible
// the inverse is the zero matrix and the returned box has zero size; callers must treat a
// non-positive dimension as "unknown" and draw everything rather than cull.
CameraViewBox GetViewportBoundsInSpace(const ViewportRegion *viewport, Matrix3x3 space_to_pixel_mtx)
{
    return ViewportBoundsWithin(viewport, space_to_pixel_mtx, CAMERA_FAR_DEPTH_RATIO);
}

// GetViewportBoundsInSpace with ground up to `far_ratio` camera distances away kept (see below).
static CameraViewBox ViewportBoundsWithin(const ViewportRegion *viewport, Matrix3x3 space_to_pixel_mtx, float far_ratio)
{
    Matrix3x3 M_pixel_to_space = MatrixInvert_3x3(space_to_pixel_mtx);

    // Perspective view: pixels above the horizon see no ground, and ground near the horizon is
    // unboundedly far away, so the plain four-corner mapping is meaningless there. Instead clip the
    // pixel rectangle to the part that sees ground within the far limit, and box the ground those
    // clipped corners map to. The inverse's w is the reciprocal of the forward depth, so "ground no
    // further than CAMERA_FAR_DEPTH_RATIO" is the half-plane  w >= 1 / CAMERA_FAR_DEPTH_RATIO.
    if (MatrixIsProjective(M_pixel_to_space))
    {
        const float min_w = 1.0f / far_ratio;
        Vector2d rect[4] = {
            viewport->pixel_origin,
            {viewport->pixel_end.x, viewport->pixel_origin.y},
            viewport->pixel_end,
            {viewport->pixel_origin.x, viewport->pixel_end.y}};

        // Sutherland-Hodgman against the single half-plane w >= min_w (w is linear in pixel x, y).
        Vector2d kept[5];
        int kept_count = 0;
        for (int i = 0; i < 4; i++)
        {
            Vector2d current = rect[i];
            Vector2d next = rect[(i + 1) % 4];
            float w_current = MatrixW_3x3_Vector2d(M_pixel_to_space, current) - min_w;
            float w_next = MatrixW_3x3_Vector2d(M_pixel_to_space, next) - min_w;
            if (w_current >= 0.0f)
            {
                kept[kept_count++] = current;
            }
            if ((w_current >= 0.0f) != (w_next >= 0.0f))
            {
                float t = w_current / (w_current - w_next);
                kept[kept_count++] = (Vector2d){current.x + (next.x - current.x) * t,
                                                current.y + (next.y - current.y) * t};
            }
        }

        if (kept_count == 0)
        {
            return (CameraViewBox){ZERO_VECTOR_2D, ZERO_VECTOR_2D}; // Sees no ground: empty box.
        }

        Vector2d ground[5];
        for (int i = 0; i < kept_count; i++)
        {
            ground[i] = TransformCoordinates(M_pixel_to_space, kept[i]);
        }
        Matrix2x2 ground_aabb = CalcAABBCoords_Tight(ground, kept_count, ZERO_VECTOR_2D);
        return (CameraViewBox){{ground_aabb.col1.x, ground_aabb.col1.y},
                               {ground_aabb.col2.x - ground_aabb.col1.x, ground_aabb.col2.y - ground_aabb.col1.y}};
    }

    // Map each corner of the viewport's pixel rectangle into the source space.
    Vector2d viewport_coords[] = {
        TransformCoordinates(M_pixel_to_space, viewport->pixel_origin),
        TransformCoordinates(M_pixel_to_space, (Vector2d){(float)viewport->pixel_end.x, viewport->pixel_origin.y}),
        TransformCoordinates(M_pixel_to_space, (Vector2d){viewport->pixel_origin.x, (float)viewport->pixel_end.y}),
        TransformCoordinates(M_pixel_to_space, viewport->pixel_end)
    };

    // Enclose the mapped corners in a tight AABB.
    Matrix2x2 aabb = CalcAABBCoords_Tight(viewport_coords, 4, ZERO_VECTOR_2D);

    CameraViewBox bounds;
    bounds.origin = (Vector2d){aabb.col1.x, aabb.col1.y};
    bounds.dimensions = (Vector2d){aabb.col2.x - aabb.col1.x, aabb.col2.y - aabb.col1.y};
    return bounds;
}

Vector2d TransformCoordinates(Matrix3x3 transformation_mtx, Vector2d coordinates_to_transform)
{
    return MatrixMultiply_3x3_Vector2d(transformation_mtx, coordinates_to_transform);
}
// Camera2d CreateCamera2d(Frame2d destination_frame, Frame2d source_frame)
// {
//     Camera2d camera = {0};
//     camera.destination_origin = destination_frame.origin_in_parent;
//     camera.destination_basis = destination_frame.basis;
//     float source_scale = VectorMagnitude_2d(source_frame.basis.u);
//     camera.zoom = source_scale > 0.0001f ? (1.0f / source_scale) : 1.0f;
//     camera.target_zoom = camera.zoom;
//     camera.rotation = VectorRadians_2d(source_frame.basis.u);
//     camera.source_basis = source_frame.basis;
//     camera.source_focus_coords = source_frame.origin_in_parent;
//     camera.target_source_focus_coords = source_frame.origin_in_parent;

//     // Calculate the source-to-destination transform for the two coordinate spaces.
//     camera.source_to_dest_mtx = MtxTransform_GetLocalToParent(source_frame);
//     camera.dest_to_source_mtx = MatrixInvert_3x3(camera.source_to_dest_mtx);
//     return camera;
// }

// void Camera_SetDestinationFrame(Camera2d *cam, Frame2d destination_frame)
// {
//     if (!cam)
//     {
//         return;
//     }

//     cam->destination_basis = destination_frame.basis;
//     cam->destination_origin = destination_frame.origin_in_parent;
//     UpdateCameraFull(cam);
// }

// void Camera_SetSourceFrame(Camera2d *cam, Frame2d source_frame)
// {
//     if (!cam)
//     {
//         return;
//     }

//     // Source frame controls the focus anchor and implied zoom/rotation basis context.
//     float source_scale = VectorMagnitude_2d(source_frame.basis.u);
//     if (source_scale > 0.0001f)
//     {
//         cam->zoom = 1.0f / source_scale;
//         cam->target_zoom = cam->zoom;
//     }
//     cam->rotation = VectorRadians_2d(source_frame.basis.u);
//     cam->source_basis = source_frame.basis;
//     cam->source_focus_coords = source_frame.origin_in_parent;
//     cam->target_source_focus_coords = source_frame.origin_in_parent;
//     UpdateCameraFull(cam);
// }

// Basis2d Camera_GetSourceBasis(const Camera2d *cam)
// {
//     if (!cam)
//     {
//         return IDENTITY_BASIS_2D;
//     }

//     return cam->source_basis;
// }

// Vector2d Camera_GetBasisScale(const Camera2d *cam)
// {
//     if (!cam)
//     {
//         return ZERO_VECTOR_2D;
//     }

//     Basis2d source_basis = Camera_GetSourceBasis(cam);
//     return Frame_GetBasisScaling(source_basis, cam->destination_basis);
// }

// Vector2d Camera_GetSourceOriginInDestination(const Camera2d *cam)
// {
//     if (!cam)
//     {
//         return ZERO_VECTOR_2D;
//     }

//     return (Vector2d){cam->source_to_dest_mtx.col3.x, cam->source_to_dest_mtx.col3.y};
// }

// Vector2d Camera_GetDestinationOriginInSource(const Camera2d *cam)
// {
//     if (!cam)
//     {
//         return ZERO_VECTOR_2D;
//     }

//     return (Vector2d){cam->dest_to_source_mtx.col3.x, cam->dest_to_source_mtx.col3.y};
// }

// void PanCamera(Camera2d *cam, Vector2d delta)
// {
//     // Simply move the target ahead. The smooth loop will handle the rest.
//     cam->target_source_focus_coords = VectorSum_2d(cam->target_source_focus_coords, delta);
// }

// void FollowTarget(Camera2d *cam, Vector2d source_focus_coords)
// {
//     // If tracking, snap the camera's target directly to them
//     cam->target_source_focus_coords = source_focus_coords;
// }

// void ZoomCamera(Camera2d *cam, float zoom_factor)
// {
//     cam->target_zoom *= zoom_factor;
//     UpdateCameraFull(cam); // Needs full re-bake because basis changes
// }

// void RotateCamera(Camera2d *cam, float rotation_angle)
// {
//     cam->rotation += rotation_angle;
//     UpdateCameraFull(cam); // Needs full re-bake because basis changes
// }

// // This handles the smooth catch-up and re-anchors the translation columns.
// void UpdateCameraSmoothingTick(Camera2d *cam)
// {
//     // Smoothly slide 15% of the remaining distance toward the target destination
//     // Track if we need to completely rebuild the basis vectors this frame
//     bool basis_changed = false;
//     bool pan_changed = false;
//     // Smoothly interpolate zoom scalar (using an epsilon check to prevent endless micro-math)
//     if (fabsf(cam->target_zoom - cam->zoom) > 0.01f)
//     {
//         cam->zoom += (cam->target_zoom - cam->zoom) * 0.15f;
//         basis_changed = true;
//     }
//     else
//     {
//         cam->zoom = cam->target_zoom; // Snap to target when incredibly close
//     }

//     // Smoothly interpolate position vectors
//     if (cam->target_source_focus_coords.x != cam->source_focus_coords.x || cam->target_source_focus_coords.y != cam->source_focus_coords.y)
//     {
//         cam->source_focus_coords.x += (cam->target_source_focus_coords.x - cam->source_focus_coords.x) * 0.15f;
//         cam->source_focus_coords.y += (cam->target_source_focus_coords.y - cam->source_focus_coords.y) * 0.15f;
//         pan_changed = true;
//     }

//     // Re-bake Matrix based on what changed
//     if (basis_changed)
//     {
//         // cam->source_basis = Basis_BuildLocalToParent(cam->source_focus_coords, cam->rotation, (Vector2d){1.0f / cam->zoom, 1.0f / cam->zoom});
//         // Frame2d source_frame = CreateFrame2d(cam->source_basis, cam->destination_origin, ZERO_VECTOR_2D);
//         // Frame2d destination_frame = CreateFrame2d(cam->destination_basis, cam->destination_origin, ZERO_VECTOR_2D);

//         // Rebuild the source-to-destination mapping with the updated source focus.
//         cam->source_to_dest_mtx = MtxTransform_BuildLocalToParent(cam->source_focus_coords, cam->rotation, (Vector2d){1.0f / cam->zoom, 1.0f / cam->zoom});
//         cam->source_basis = (Basis2d){.u = {cam->source_to_dest_mtx.col1.x, cam->source_to_dest_mtx.col1.y},
//                                       .v = {cam->source_to_dest_mtx.col2.x, cam->source_to_dest_mtx.col2.y}};
//     }

//     // Always apply the current frame's smoothed camera position to translation columns
//     if (pan_changed)
//     {
//         cam->source_to_dest_mtx.col3.x = cam->destination_origin.x -
//                                          ((cam->source_focus_coords.x * cam->source_to_dest_mtx.col1.x) +
//                                           (cam->source_focus_coords.y * cam->source_to_dest_mtx.col2.x));

//         cam->source_to_dest_mtx.col3.y = cam->destination_origin.y -
//                                          ((cam->source_focus_coords.x * cam->source_to_dest_mtx.col1.y) +
//                                           (cam->source_focus_coords.y * cam->source_to_dest_mtx.col2.y));
//     }

//     // Keep inverse matrix updated for pixel picking
//     if (basis_changed || pan_changed)
//     {
//         cam->dest_to_source_mtx = MatrixInvert_3x3(cam->source_to_dest_mtx);
//     }
// }

// void UpdateCameraFull(Camera2d *cam)
// {
//     // cam->source_basis = BuildSourceBasisFromView(cam);
//     // Frame2d source_frame = CreateFrame2d(cam->source_basis, cam->source_focus_coords, ZERO_VECTOR_2D);
//     // Frame2d destination_frame = CreateFrame2d(cam->destination_basis, cam->destination_origin, ZERO_VECTOR_2D);

//     // Generate the source-to-destination transform from the updated camera basis and focus.
//     cam->source_to_dest_mtx = MtxTransform_BuildLocalToParent(cam->source_focus_coords, cam->rotation, (Vector2d){1.0f / cam->zoom, 1.0f / cam->zoom});
//     cam->source_basis = (Basis2d){.u = {cam->source_to_dest_mtx.col1.x, cam->source_to_dest_mtx.col1.y},
//                                       .v = {cam->source_to_dest_mtx.col2.x, cam->source_to_dest_mtx.col2.y}};

//     // Re-anchor translation using the destination-space origin so the current source focus lands there.
//     cam->source_to_dest_mtx.col3.x = cam->destination_origin.x -
//                                      ((cam->source_focus_coords.x * cam->source_to_dest_mtx.col1.x) +
//                                       (cam->source_focus_coords.y * cam->source_to_dest_mtx.col2.x));

//     cam->source_to_dest_mtx.col3.y = cam->destination_origin.y -
//                                      ((cam->source_focus_coords.x * cam->source_to_dest_mtx.col1.y) +
//                                       (cam->source_focus_coords.y * cam->source_to_dest_mtx.col2.y));

//     // Always maintain the inverse matrix for parent-to-child picking.
//     cam->dest_to_source_mtx = MatrixInvert_3x3(cam->source_to_dest_mtx);
// }
