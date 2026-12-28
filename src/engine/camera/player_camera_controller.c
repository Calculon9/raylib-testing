/**********************************************************************************************
 *
 * PLAYER CAMERA CONTROLLER MODULE (implementation)
 *
 **********************************************************************************************/
#include "camera/player_camera_controller.h"
#include <math.h>
#include "common/common.h" // PI
// Feel of the camera.
#define PLAYER_CAMERA_WHEEL_STEP 0.75f   // Arm length per wheel notch (source units)
#define PLAYER_CAMERA_MIN_TILT 0.15f     // Nearly straight down (radians from straight down)
#define PLAYER_CAMERA_PIVOT_RISE 0.5f    // How far the third-person pivot sits above the head (source units)
#define PLAYER_CAMERA_BLEND_DISTANCE 1.5f // The pivot's rise and shoulder, and the tilt limit, are fully third person by here
// The lens: a 70 degree horizontal field of view, its orbit focus 1 unit ahead of the eye (so its near plane, a tenth of
// that, is close enough for the inside of a room) and its far limit 400 of those (400 units away).
#define PLAYER_CAMERA_FOV (70.0f * RADIANS_PER_DEGREE)
#define PLAYER_CAMERA_FOCUS_DISTANCE 1.0f
#define PLAYER_CAMERA_FAR_RATIO 400.0f
#define PLAYER_CAMERA_LET_OUT_RATE 8.0f // How fast the arm lengthens after an obstacle clears (per second)
// How far into third person the arm is, 0 (at the head) to 1 (fully out): what the pivot offsets and the tilt limit follow.
static float ThirdPersonBlend(const PlayerCameraController *ctrl)
{
    return fminf(1.0f, ctrl->target_distance / PLAYER_CAMERA_BLEND_DISTANCE);
}
// A camera with only `rotation` and `tilt` set, for Camera_Heading / Camera_LookDirection (which read only those).
static Camera2d ViewAngles(const PlayerCameraController *ctrl)
{
    Camera2d angles = {0};
    angles.rotation = ctrl->rotation;
    angles.tilt = ctrl->tilt;
    return angles;
}
// Keep the tilt inside its range: nearly straight down to the first-person limit, easing to the third-person limit as the
// arm comes out.
static void ClampTilt(PlayerCameraController *ctrl)
{
    const float max_tilt = CAMERA_EYE_MAX_TILT + ((((PI * 0.5f) + PLAYER_CAMERA_THIRD_MAX_UP) - CAMERA_EYE_MAX_TILT) *
                                                  ThirdPersonBlend(ctrl));
    ctrl->tilt = fminf(max_tilt, fmaxf(PLAYER_CAMERA_MIN_TILT, ctrl->tilt));
}
PlayerCameraController CreatePlayerCameraController(Camera2d *camera)
{
    PlayerCameraController ctrl = {0};
    ctrl.camera = camera;
    ctrl.tilt = PI * 0.5f;
    return ctrl;
}
void PlayerController_Begin(PlayerCameraController *ctrl, float rotation, float distance)
{
    if (!ctrl)
    {
        return;
    }
    ctrl->rotation = rotation;
    ctrl->tilt = PI * 0.5f;
    ctrl->target_distance = fminf(PLAYER_CAMERA_MAX_DISTANCE, fmaxf(0.0f, distance));
    ctrl->shown_distance = ctrl->target_distance;
}
void PlayerController_Look(PlayerCameraController *ctrl, float yaw, float pitch)
{
    if (!ctrl || !isfinite(yaw) || !isfinite(pitch))
    {
        return;
    }
    ctrl->rotation += yaw;
    ctrl->tilt += pitch;
    ClampTilt(ctrl);
}
void PlayerController_Zoom(PlayerCameraController *ctrl, float notches)
{
    if (!ctrl || !isfinite(notches))
    {
        return;
    }
    ctrl->target_distance = fminf(PLAYER_CAMERA_MAX_DISTANCE,
                                  fmaxf(0.0f, ctrl->target_distance - (notches * PLAYER_CAMERA_WHEEL_STEP)));
    ClampTilt(ctrl); // Moving back from the head narrows the tilt range
}
Vector2d PlayerController_Heading(const PlayerCameraController *ctrl)
{
    const Camera2d angles = ViewAngles(ctrl);
    return Camera_Heading(&angles);
}
PlayerCameraRig PlayerController_Rig(const PlayerCameraController *ctrl, Vector3d head)
{
    const Camera2d angles = ViewAngles(ctrl);
    const Vector2d heading = Camera_Heading(&angles);
    const float blend = ThirdPersonBlend(ctrl);
    // Screen right is the heading turned a quarter turn clockwise; the pivot is that far to its right and up from the head.
    const Vector3d offset = {-heading.y * ctrl->shoulder * blend, heading.x * ctrl->shoulder * blend,
                             PLAYER_CAMERA_PIVOT_RISE * blend};
    const Vector3d look = Camera_LookDirection(&angles);
    return (PlayerCameraRig){.pivot = VectorSum_3d(head, offset), .look = look};
}
void PlayerController_Place(PlayerCameraController *ctrl, const PlayerCameraRig *rig, float allowed_distance, float dt)
{
    if (!ctrl || !ctrl->camera || !rig)
    {
        return;
    }
    // Pulled in at once (never through a wall), let out gently.
    const float limit = fminf(fmaxf(0.0f, allowed_distance), ctrl->target_distance);
    if (limit < ctrl->shown_distance)
    {
        ctrl->shown_distance = limit;
    }
    else
    {
        ctrl->shown_distance += (limit - ctrl->shown_distance) * fminf(1.0f, PLAYER_CAMERA_LET_OUT_RATE * dt);
    }
    const Vector3d eye = VectorDiff_3d(rig->pivot, VectorScale_3d(rig->look, ctrl->shown_distance));
    ctrl->camera->view_3d = true;
    ctrl->camera->far_ratio = PLAYER_CAMERA_FAR_RATIO;
    Camera_PlaceEye(ctrl->camera, eye, ctrl->rotation, ctrl->tilt, PLAYER_CAMERA_FOV, PLAYER_CAMERA_FOCUS_DISTANCE);
}
Ray3d PlayerController_AimRay(const PlayerCameraController *ctrl, const PlayerCameraRig *rig)
{
    return (Ray3d){VectorDiff_3d(rig->pivot, VectorScale_3d(rig->look, ctrl->shown_distance)), rig->look};
}
