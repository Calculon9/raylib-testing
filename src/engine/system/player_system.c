/**********************************************************************************************
*
PLAYER SYSTEM MODULE (implementation)
*
**********************************************************************************************/
#include "system/player_system.h"

#include <math.h>

#include "raylib.h"                  // DisableCursor / EnableCursor, GetMouseDelta, IsKeyDown, SetExitKey
#include "camera/camera.h"           // Camera_PlaceEye, Camera_Heading, Camera_LookDirection
#include "persistence/scene_io.h"    // SceneIO_SetStatus (the info strip's status line)
#include "system/graphics_settings.h" // The Look speed option
#include "system/systems.h"          // frame_counter, TogglePause
#include "world/world.h"             // World2d (its mode: RUNNING / PAUSED)
#include "system/ui/body3d_fields.h" // Body3dFields_SelectedBody
#include "system/universe_system.h"  // UniverseSystem_GetCameraState / SetCameraState
#include "world/universe.h"          // G_Universe
#include "world/world3d.h"           // World3d_BodyOfId, World3d_RayToLocal, World3d_RayCast, World3d_LocalToRootMatrix

// Feel of the controls.
#define PLAYER_LOOK_SENSITIVITY 0.0025f // Radians per pixel of mouse movement at Look speed 1
#define PLAYER_WALK_SPEED 4.0f          // World-local units per second
#define PLAYER_WALK_RESPONSE 12.0f      // How fast the level velocity eases toward the wanted one (per second)
#define PLAYER_WHEEL_STEP 0.75f         // Camera distance per wheel notch (source units)
#define PLAYER_MIN_TILT 0.15f           // Nearly straight down (radians from straight down)
// The camera: a 70 degree horizontal field of view, its orbit focus 1 unit ahead of the eye (so its near plane, a tenth
// of that, is close enough for the inside of a room) and its far limit 400 of those (400 units away).
#define PLAYER_FOV (70.0f * PI / 180.0f)
#define PLAYER_FOCUS_DISTANCE 1.0f
#define PLAYER_FAR_RATIO 400.0f
#define PLAYER_EYE_HEIGHT 0.8f   // The eye's height as a share of the body's top above its centre
#define PLAYER_CAMERA_MARGIN 0.2f // How far the third-person camera keeps in front of what it would pass into
#define PLAYER_FLOOR_CLEARANCE 0.15f

static bool s_active = false;
static EntityId s_body_id = INVALID_ENTITY_ID;
static float s_rotation = 0.0f;   // The view's heading (the camera's rotation)
static float s_tilt = PI * 0.5f;  // The view's tilt from straight down (level at PI / 2)
static float s_distance = 0.0f;   // Wanted camera distance behind the head (0: first person)
static float s_shown_distance = 0.0f; // Where it is after the third-person ray, eased outward
static bool s_hide_body = true;   // The camera is inside or right behind the head
static bool s_skip_mouse = false; // The first frame after the cursor is captured jumps; ignore its movement
static Camera2d s_editor_camera;  // The editor's camera, put back on exit

bool PlayerSystem_IsActive(void)
{
    return s_active;
}

// A camera with only `rotation` and `tilt` set, for Camera_Heading / Camera_LookDirection (which read only those).
static Camera2d ViewAngles(void)
{
    Camera2d angles = {0};
    angles.rotation = s_rotation;
    angles.tilt = s_tilt;
    return angles;
}

// Enter play mode on the selected body (see the header).
static void Enter(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body || body->id == INVALID_ENTITY_ID)
    {
        SceneIO_SetStatus("Select a 3D body to play");
        return;
    }
    if (!(body->inv_mass > 0.0f))
    {
        SceneIO_SetStatus("That body cannot move (static or pinned)");
        return;
    }
    UniverseSystem_GetCameraState(&s_editor_camera);
    s_active = true;
    s_body_id = body->id;
    // Start looking level along the editor's heading, in first person.
    s_rotation = G_Universe.camera.rotation;
    s_tilt = PI * 0.5f;
    s_distance = 0.0f;
    s_shown_distance = 0.0f;
    s_hide_body = true;
    s_skip_mouse = true;
    G_Universe.camera.view_3d = true;
    G_Universe.camera.far_ratio = PLAYER_FAR_RATIO;
    DisableCursor();
    SetExitKey(KEY_NULL); // Esc leaves play mode rather than closing the game
    SceneIO_SetStatus("Playing: Esc to stop");
    PlayerSystem_PlaceCamera();
}

void PlayerSystem_Exit(void)
{
    if (!s_active)
    {
        return;
    }
    s_active = false;
    s_body_id = INVALID_ENTITY_ID;
    EnableCursor();
    SetExitKey(KEY_ESCAPE); // raylib's default exit key again
    UniverseSystem_SetCameraState(&s_editor_camera); // Its view, 3D flag, focus height and far limit as they were
}

void PlayerSystem_Toggle(void)
{
    if (s_active)
    {
        PlayerSystem_Exit();
    }
    else
    {
        Enter();
    }
}

// A root-space (camera-space) direction across the ground in `world`'s local space, level and unit length; zero when it
// has no level part there.
static Vector3d LevelInWorld(const World2d *world, Vector2d root_direction)
{
    Ray3d local;
    if (!World3d_RayToLocal(world, (Ray3d){ZERO_VECTOR_3D, (Vector3d){root_direction.x, root_direction.y, 0.0f}}, &local))
    {
        return ZERO_VECTOR_3D;
    }
    Vector3d level = {local.direction.x, local.direction.y, 0.0f};
    float length = VectorMagnitude_3d(level);
    return (length > 1e-6f) ? VectorScale_3d(level, 1.0f / length) : ZERO_VECTOR_3D;
}

void PlayerSystem_UpdateInput(const InputFrame *input)
{
    if (!s_active)
    {
        return;
    }
    const bool ctrl = input && input->ctrl_down;
    if (IsKeyPressed(KEY_ESCAPE) || (ctrl && IsKeyPressed(KEY_P)))
    {
        PlayerSystem_Exit();
        return;
    }
    World2d *world = NULL;
    Body3d *body = World3d_BodyOfId(s_body_id, &world);
    if (!body || !world)
    {
        SceneIO_SetStatus("The played body is gone");
        PlayerSystem_Exit();
        return;
    }
    // P (without Ctrl) runs or pauses the played body's world, as Space does a world in the editor.
    if (!ctrl && IsKeyPressed(KEY_P))
    {
        TogglePause(world);
        SceneIO_SetStatus(world->mode == RUNNING ? "World running" : "World paused");
    }

    // Mouse look. Screen right is the heading turned clockwise on screen, which is a smaller rotation (see
    // Camera_Heading); moving the mouse down looks down, toward tilt 0.
    Vector2 delta = GetMouseDelta();
    if (s_skip_mouse)
    {
        delta = (Vector2){0.0f, 0.0f};
        s_skip_mouse = false;
    }
    // The base rate times the Look speed option (GRAPHICS tab).
    const float sensitivity = PLAYER_LOOK_SENSITIVITY * GraphicsSettings_Get()->look_speed;
    s_rotation -= delta.x * sensitivity;
    s_tilt = fminf(CAMERA_EYE_MAX_TILT, fmaxf(PLAYER_MIN_TILT, s_tilt - (delta.y * sensitivity)));

    // The wheel: up moves in toward the head (first person at 0), down out behind it.
    float wheel = input ? input->wheel_delta : 0.0f;
    s_distance = fminf(PLAYER_MAX_DISTANCE, fmaxf(0.0f, s_distance - (wheel * PLAYER_WHEEL_STEP)));

    // Walking: W, A, S, D along the heading and its right (in the body's world), eased toward the wanted level velocity.
    const Camera2d angles = ViewAngles();
    const Vector2d heading = Camera_Heading(&angles);
    const Vector2d right = {-heading.y, heading.x}; // Screen right (the heading turned a quarter turn clockwise)
    const Vector3d forward_local = LevelInWorld(world, heading);
    const Vector3d right_local = LevelInWorld(world, right);
    Vector3d wish = ZERO_VECTOR_3D;
    wish = VectorSum_3d(wish, VectorScale_3d(forward_local, (IsKeyDown(KEY_W) ? 1.0f : 0.0f) - (IsKeyDown(KEY_S) ? 1.0f : 0.0f)));
    wish = VectorSum_3d(wish, VectorScale_3d(right_local, (IsKeyDown(KEY_D) ? 1.0f : 0.0f) - (IsKeyDown(KEY_A) ? 1.0f : 0.0f)));
    const float wish_length = VectorMagnitude_3d(wish);
    if (wish_length > 1e-6f)
    {
        wish = VectorScale_3d(wish, PLAYER_WALK_SPEED / wish_length); // Diagonals no faster than straight
        Body3d_Wake(body);
    }
    const float blend = fminf(1.0f, PLAYER_WALK_RESPONSE * frame_counter.delta_time);
    body->linear_velocity.x += (wish.x - body->linear_velocity.x) * blend;
    body->linear_velocity.y += (wish.y - body->linear_velocity.y) * blend;

    // Upright, facing the heading (its own +y forward), with no spin.
    if (VectorMagnitude_3d(forward_local) > 0.5f)
    {
        const float yaw = atan2f(forward_local.y, forward_local.x) - (PI * 0.5f);
        body->orientation = Quaternion_FromAxisAngle((Vector3d){0.0f, 0.0f, 1.0f}, yaw);
    }
    body->angular_velocity = ZERO_VECTOR_3D;
}

void PlayerSystem_PlaceCamera(void)
{
    if (!s_active)
    {
        return;
    }
    World2d *world = NULL;
    const Body3d *body = World3d_BodyOfId(s_body_id, &world);
    if (!body || !world)
    {
        return; // The next input frame leaves play mode
    }

    // The head: above the body's centre by a share of its top (its own z is kept upright), in the world and in root space.
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    const Vector3d head = {body->position.x, body->position.y, body->position.z + (high.z * PLAYER_EYE_HEIGHT)};
    const Vector4d head_root4 = Matrix4x4_MultiplyVector(World3d_LocalToRootMatrix(world), (Vector4d){head.x, head.y, head.z, 1.0f});
    const Vector3d head_root = {head_root4.x, head_root4.y, head_root4.z};
    const Camera2d angles = ViewAngles();
    const Vector3d look = Camera_LookDirection(&angles);

    // Third person: as far back as wanted, short of the first body or the floor a ray back from the head meets.
    float allowed = s_distance;
    Ray3d back;
    if (s_distance > 0.0f && World3d_RayToLocal(world, (Ray3d){head_root, VectorScale_3d(look, -1.0f)}, &back))
    {
        // Start the ray outside the body itself (the head is inside it). Its direction is not unit length in the
        // world, so t stays in root units: the body's reach is turned into root units by that length.
        const float scale = VectorMagnitude_3d(back.direction);
        const float start = (scale > 1e-6f) ? (Body3d_BoundingRadius(body) + PLAYER_CAMERA_MARGIN) / scale : 0.0f;
        Ray3d outside = {VectorSum_3d(back.origin, VectorScale_3d(back.direction, start)), back.direction};
        float t = 0.0f;
        if (World3d_RayCast(world->world3d, outside, 0, &t) >= 0)
        {
            allowed = fminf(allowed, start + t - PLAYER_CAMERA_MARGIN);
        }
        // The world's border walls and its blocks (solid and absent cells), from the head itself (it is not in one).
        if (World3d_RayCastStatic(world, back, allowed + PLAYER_CAMERA_MARGIN, &t))
        {
            allowed = fminf(allowed, t - PLAYER_CAMERA_MARGIN);
        }
        // The floor (the world's ground at height 0).
        if (back.direction.z < -1e-6f)
        {
            allowed = fminf(allowed, (PLAYER_FLOOR_CLEARANCE - back.origin.z) / back.direction.z);
        }
        allowed = fmaxf(0.0f, allowed);
    }
    else
    {
        allowed = 0.0f;
    }
    // Pulled in at once (never through a wall), let out gently.
    if (allowed < s_shown_distance)
    {
        s_shown_distance = allowed;
    }
    else
    {
        s_shown_distance += (allowed - s_shown_distance) * fminf(1.0f, 8.0f * frame_counter.delta_time);
    }
    s_hide_body = s_shown_distance < Body3d_BoundingRadius(body) * 1.5f;

    const Vector3d eye = VectorDiff_3d(head_root, VectorScale_3d(look, s_shown_distance));
    G_Universe.camera.view_3d = true;
    G_Universe.camera.far_ratio = PLAYER_FAR_RATIO;
    Camera_PlaceEye(&G_Universe.camera, eye, s_rotation, s_tilt, PLAYER_FOV, PLAYER_FOCUS_DISTANCE);
}

bool PlayerSystem_HidesBody(EntityId id)
{
    return s_active && id == s_body_id && s_hide_body;
}
