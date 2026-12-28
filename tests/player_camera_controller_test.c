// Play camera controller check (camera/player_camera_controller.h): the tilt limits in first and third person, the arm's
// range, the rig's pivot (the head itself in first person, offset in third) and the arm pulling in at once and letting out
// gently. The Camera module's three functions the controller calls are stubbed here, so no frames, window or world are
// needed; the stub heading is (cos rotation, sin rotation) and the look follows Camera_LookDirection's own formula.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_player_camera; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include "camera/player_camera_controller.h"
static int s_failures = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                                             \
            s_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)
//----------------------------------------------------------------------------------
// Camera stubs
//----------------------------------------------------------------------------------
static int s_place_calls = 0;
static Vector3d s_placed_eye;
Vector2d Camera_Heading(const Camera2d *cam)
{
    return (Vector2d){cosf(cam->rotation), sinf(cam->rotation)};
}
Vector3d Camera_LookDirection(const Camera2d *cam)
{
    const Vector2d heading = Camera_Heading(cam);
    const float s = sinf(cam->tilt);
    return (Vector3d){heading.x * s, heading.y * s, -cosf(cam->tilt)};
}
void Camera_PlaceEye(Camera2d *cam, Vector3d eye, float rotation, float tilt, float fov, float focus_distance)
{
    (void)cam;
    (void)rotation;
    (void)tilt;
    (void)fov;
    (void)focus_distance;
    s_placed_eye = eye;
    s_place_calls++;
}
static bool Near(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
}
int main(void)
{
    Camera2d camera = {0};
    PlayerCameraController ctrl = CreatePlayerCameraController(&camera);
    const float level = PI * 0.5f;
    // First person: the tilt runs from nearly straight down to the eye limit, and the rig sits at the head.
    PlayerController_Begin(&ctrl, 0.0f, 0.0f);
    CHECK(Near(ctrl.tilt, level));
    PlayerController_Look(&ctrl, 0.0f, 10.0f); // Looks up far past any limit
    CHECK(Near(ctrl.tilt, CAMERA_EYE_MAX_TILT));
    PlayerController_Look(&ctrl, 0.0f, -10.0f);
    CHECK(ctrl.tilt > 0.0f && ctrl.tilt < 0.3f); // Nearly straight down, not flat on it
    ctrl.shoulder = 0.6f;
    PlayerController_Begin(&ctrl, 0.0f, 0.0f);
    PlayerCameraRig rig = PlayerController_Rig(&ctrl, (Vector3d){1.0f, 2.0f, 3.0f});
    CHECK(Near(rig.pivot.x, 1.0f) && Near(rig.pivot.y, 2.0f) && Near(rig.pivot.z, 3.0f)); // At the head
    // Third person: the tilt may look up only 30 degrees above level, and the pivot is beside and above the head.
    PlayerController_Begin(&ctrl, 0.0f, 4.0f);
    PlayerController_Look(&ctrl, 0.0f, 10.0f);
    CHECK(Near(ctrl.tilt, level + PLAYER_CAMERA_THIRD_MAX_UP));
    PlayerController_Begin(&ctrl, 0.0f, 4.0f);
    rig = PlayerController_Rig(&ctrl, (Vector3d){1.0f, 2.0f, 3.0f});
    CHECK(rig.pivot.z > 3.0f);                      // Raised
    CHECK(Near(rig.pivot.x, 1.0f));                 // Heading along +x: the right is -y
    CHECK(Near(rig.pivot.y, 2.0f + 0.6f));          // (-heading.y, heading.x) * shoulder = (0, 0.6)
    // Zooming back from the head in first person while looking up narrows the tilt range at once.
    PlayerController_Begin(&ctrl, 0.0f, 0.0f);
    PlayerController_Look(&ctrl, 0.0f, 10.0f);
    PlayerController_Zoom(&ctrl, -8.0f); // Wheel down: out
    CHECK(Near(ctrl.target_distance, 6.0f));
    CHECK(Near(ctrl.tilt, level + PLAYER_CAMERA_THIRD_MAX_UP));
    PlayerController_Zoom(&ctrl, -100.0f);
    CHECK(Near(ctrl.target_distance, PLAYER_CAMERA_MAX_DISTANCE));
    PlayerController_Zoom(&ctrl, 100.0f);
    CHECK(Near(ctrl.target_distance, 0.0f));
    // The arm: pulled in at once by an obstacle, let out gently, never past the wanted length.
    PlayerController_Begin(&ctrl, 0.0f, 4.0f);
    rig = PlayerController_Rig(&ctrl, ZERO_VECTOR_3D);
    PlayerController_Place(&ctrl, &rig, 1.0f, 1.0f / 60.0f);
    CHECK(Near(ctrl.shown_distance, 1.0f));
    PlayerController_Place(&ctrl, &rig, 100.0f, 1.0f / 60.0f);
    CHECK(ctrl.shown_distance > 1.0f && ctrl.shown_distance < 4.0f); // Out a little, not all at once
    for (int i = 0; i < 600; i++)
    {
        PlayerController_Place(&ctrl, &rig, 100.0f, 1.0f / 60.0f);
    }
    CHECK(Near(ctrl.shown_distance, 4.0f)); // Out to the wanted length and no further
    CHECK(camera.view_3d);
    CHECK(s_place_calls > 0);
    // The aim ray starts at the eye and runs along the look direction.
    const Ray3d ray = PlayerController_AimRay(&ctrl, &rig);
    CHECK(Near(ray.origin.x, s_placed_eye.x) && Near(ray.origin.y, s_placed_eye.y) && Near(ray.origin.z, s_placed_eye.z));
    CHECK(Near(ray.direction.x, rig.look.x) && Near(ray.direction.z, rig.look.z));
    if (s_failures == 0)
    {
        printf("player camera controller: all checks passed\n");
        return 0;
    }
    printf("player camera controller: %d check(s) failed\n", s_failures);
    return 1;
}
