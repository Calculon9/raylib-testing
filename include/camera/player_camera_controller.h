/**********************************************************************************************
 *
 * PLAYER CAMERA CONTROLLER MODULE
 *
 * The camera of play mode: an eye that follows a possessed body, in first person or third. It is the
 * sibling of OrbitCameraController (camera.h), which the editor uses to orbit, pan and zoom a ground focus:
 * both are a small struct bound to a Camera2d, created once and operated on by name. This one owns the
 * CONTROL ROTATION (the view's heading and tilt, which the walking and the aim also read) and a SPRING ARM
 * (the camera's distance behind its pivot), and places the Camera2d as an eye (Camera_PlaceEye).
 *
 * THIRD PERSON, as game engines build it: the camera sits on an arm that swings out from a pivot above and
 * beside the head, so the body stands to one side of the crosshair. The arm follows the view's tilt, but the
 * tilt is limited in third person (it can look down almost to straight down, and up only to
 * PLAYER_CAMERA_THIRD_MAX_UP above level), so the character always stays in frame and looking up never
 * carries the camera down into the floor. First person keeps the full range. The limit and the pivot's
 * offsets fade in with the camera distance, so zooming between the views is continuous.
 *
 * The controller knows nothing of worlds: whatever stops the arm (a wall, the floor) is measured by the
 * caller, who passes the longest the arm may be.
 *
 **********************************************************************************************/
#ifndef PLAYER_CAMERA_CONTROLLER_H
#define PLAYER_CAMERA_CONTROLLER_H
#include "camera/camera.h"
#include "math/cvectors3d.h" // Vector3d, Ray3d
// Furthest the arm may be set (source units).
#define PLAYER_CAMERA_MAX_DISTANCE 12.0f
// How far above level a third-person view may look (radians, 30 degrees). The tilt limit eases from the first-person
// range (up to CAMERA_EYE_MAX_TILT) to this one as the camera moves back from the head.
#define PLAYER_CAMERA_THIRD_MAX_UP 0.52f
typedef struct PlayerCameraController
{
    Camera2d *camera;     // The lens this controller places
    float rotation;       // The view's heading (the camera's rotation)
    float tilt;           // The view's tilt from straight down (PI / 2 looks level)
    float target_distance; // The wanted arm length (0: first person)
    float shown_distance;  // The arm length now: pulled in at once by an obstacle, let out gently
    float shoulder;       // The pivot's offset to the right of the head in third person (units; negative = left)
} PlayerCameraController;
// Where the arm starts and which way the camera faces, in root space (the camera's space).
typedef struct PlayerCameraRig
{
    Vector3d pivot; // Where the arm starts: above and beside the head, fading to the head itself in first person
    Vector3d look;  // Unit, the direction the camera faces and aims along; the arm runs back along it (the camera sits
                    // at pivot - look * distance)
} PlayerCameraRig;
// A controller for `camera`, level, in first person, with no arm.
PlayerCameraController CreatePlayerCameraController(Camera2d *camera);
// Start a play session: look level along `rotation` with the arm `distance` long (0 = first person), already out at that
// length (so a third-person start does not swing out from the head).
void PlayerController_Begin(PlayerCameraController *ctrl, float rotation, float distance);
// Turn the view: `yaw` (radians, positive turns to the left) and `pitch` (radians, positive looks up), then keep the tilt
// inside its limits.
void PlayerController_Look(PlayerCameraController *ctrl, float yaw, float pitch);
// Move the arm by `notches` of the mouse wheel (positive in towards the head), within 0 .. PLAYER_CAMERA_MAX_DISTANCE.
void PlayerController_Zoom(PlayerCameraController *ctrl, float notches);
// The view's heading as a unit ground direction in root space (the way "forward" walks).
Vector2d PlayerController_Heading(const PlayerCameraController *ctrl);
// The rig for a head at `head` (root space): the pivot, the arm and the look direction (see the module comment).
PlayerCameraRig PlayerController_Rig(const PlayerCameraController *ctrl, Vector3d head);
// Place the camera for `rig`. The arm is `allowed_distance` long at most (what the caller measured as free of obstacles,
// at least 0), and never longer than wanted: shorter pulls it in at once, longer lets it out at a gentle pace over `dt`
// seconds. The lens is made a 3D eye view with the play field of view and far limit.
void PlayerController_Place(PlayerCameraController *ctrl, const PlayerCameraRig *rig, float allowed_distance, float dt);
// The ray through the crosshair, in root space: from the camera along its look direction.
Ray3d PlayerController_AimRay(const PlayerCameraController *ctrl, const PlayerCameraRig *rig);
#endif
