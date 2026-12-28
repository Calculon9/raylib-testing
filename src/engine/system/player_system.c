/**********************************************************************************************
*
PLAYER SYSTEM MODULE (implementation)
*
**********************************************************************************************/
#include "system/player_system.h"
#include <math.h>
#include "raylib.h"                  // DisableCursor / EnableCursor, GetMouseDelta, IsKeyDown, SetExitKey
#include "camera/player_camera_controller.h" // The play camera: control rotation, spring arm, eye placement
#include "combat/launcher.h"         // Launcher_FireEntity, Launcher_SetPointerSource (the view aims the played body's launcher)
#include "persistence/scene_io.h"    // SceneIO_SetStatus (the info strip's status line)
#include "system/gfx2d.h"            // Gfx2d_DrawCircle (the crosshair)
#include "system/graphics_settings.h" // The Look speed option and the play profile (GraphicsSettings_Get()->tools)
#include "system/player_target.h"    // The played body, 2D or 3D
#include "system/systems.h"          // frame_counter, TogglePause
#include "system/universe_system.h"  // UniverseSystem_GetCameraState / SetCameraState
#include "system/viewport_system.h"  // game_viewport (the crosshair's centre)
#include "world/universe.h"          // G_Universe
#include "world/world.h"             // World (its mode: RUNNING / PAUSED)
#include "world/world3d.h"           // World_RayToLocal, World_LocalToRootMatrix, World3d_RayCast (a 3D world's camera limits)
// Feel of the controls.
#define PLAYER_LOOK_SENSITIVITY 0.0025f // Radians per pixel of mouse movement at Look speed 1
#define PLAYER_WALK_RESPONSE 12.0f      // How fast the level velocity eases toward the wanted one (per second)
#define PLAYER_CAMERA_MARGIN 0.2f       // How far the third-person camera keeps in front of what it would pass into
#define PLAYER_FLOOR_CLEARANCE 0.15f
#define PLAYER_CROSSHAIR_DOT_PX 2.5f    // The crosshair's dot, and the dark rim round it (window pixels)
#define PLAYER_CROSSHAIR_RIM_PX 4.5f
static bool s_active = false;
static EntityId s_body_id = INVALID_ENTITY_ID;
static PlayerCameraController s_camera;  // The view: control rotation and spring arm (camera/player_camera_controller.h)
static bool s_hide_body = true;   // The camera is inside or right behind the head
static bool s_skip_mouse = false; // The first frame after the cursor is captured jumps; ignore its movement
static Camera2d s_editor_camera;  // The editor's camera, put back on exit
bool PlayerSystem_IsActive(void)
{
    return s_active;
}
// The played body's head in root space (the camera's space), at the play profile's eye height.
static Vector3d HeadInRoot(const PlayerTarget *target)
{
    const Vector3d head = PlayerTarget_Head(target, GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_EYE_HEIGHT]);
    const Vector4d head_root = Matrix4x4_MultiplyVector(World_LocalToRootMatrix(target->world),
                                                        (Vector4d){head.x, head.y, head.z, 1.0f});
    return (Vector3d){head_root.x, head_root.y, head_root.z};
}
// The camera rig for the played body now: the profile's shoulder offset is applied to the controller first.
static PlayerCameraRig CurrentRig(const PlayerTarget *target)
{
    s_camera.shoulder = GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_SHOULDER];
    return PlayerController_Rig(&s_camera, HeadInRoot(target));
}
bool PlayerSystem_AimRay(const World *world, Ray3d *out_ray)
{
    PlayerTarget target;
    if (!s_active || !world || !PlayerTarget_Find(s_body_id, &target))
    {
        return false;
    }
    // The ray through the crosshair, taken into the asking world's space.
    const PlayerCameraRig rig = CurrentRig(&target);
    return World_RayToLocal(world, PlayerController_AimRay(&s_camera, &rig), out_ray);
}
// Enter play mode on the selected body (see the header).
static void Enter(void)
{
    PlayerTarget target;
    const EntityId id = PlayerTarget_Selected();
    if (id == INVALID_ENTITY_ID || !PlayerTarget_Find(id, &target))
    {
        SceneIO_SetStatus("Select a body to play");
        return;
    }
    if (!PlayerTarget_CanMove(&target))
    {
        SceneIO_SetStatus("That body cannot move (static or pinned)");
        return;
    }
    UniverseSystem_GetCameraState(&s_editor_camera);
    s_active = true;
    s_body_id = id;
    // Start looking level along the editor's heading, in the chosen view, with the arm already out at its length (so a
    // third-person start does not swing out from the head).
    const float distance = (PlayerSystem_GetView() == PLAYER_VIEW_THIRD_PERSON)
                               ? GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_CAMERA_DISTANCE]
                               : 0.0f;
    s_camera = CreatePlayerCameraController(&G_Universe.camera);
    PlayerController_Begin(&s_camera, G_Universe.camera.rotation, distance);
    s_hide_body = (distance == 0.0f);
    s_skip_mouse = true;
    Launcher_SetPointerSource(PlayerSystem_AimRay); // The view aims the launcher while playing
    DisableCursor();
    SetExitKey(KEY_NULL); // Esc leaves play mode rather than closing the game
    SceneIO_SetStatus("Playing: Esc to stop");
    PlayerSystem_PlaceCamera();
}
PlayerView PlayerSystem_GetView(void)
{
    return (GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_THIRD_PERSON] >= 0.5f) ? PLAYER_VIEW_THIRD_PERSON
                                                                                     : PLAYER_VIEW_FIRST_PERSON;
}
void PlayerSystem_CycleView(int direction)
{
    // Wrapping step: adding the count first keeps a backward step from the first view non-negative. The view is the play
    // profile's perspective setting (saved with the other settings).
    const PlayerView next = (PlayerView)(((int)PlayerSystem_GetView() + (direction < 0 ? -1 : 1) + PLAYER_VIEW_COUNT) %
                                         PLAYER_VIEW_COUNT);
    GraphicsSettings_SetTool(GRAPHICS_TOOL_PLAY_THIRD_PERSON, (next == PLAYER_VIEW_THIRD_PERSON) ? 1.0f : 0.0f);
}
bool PlayerSystem_HidesGizmos(void)
{
    return s_active && GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_GIZMOS] < 0.5f;
}
void PlayerSystem_Exit(void)
{
    if (!s_active)
    {
        return;
    }
    s_active = false;
    s_body_id = INVALID_ENTITY_ID;
    Launcher_SetPointerSource(NULL); // Back to the mouse cursor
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
static Vector3d LevelInWorld(const World *world, Vector2d root_direction)
{
    Ray3d local;
    if (!World_RayToLocal(world, (Ray3d){ZERO_VECTOR_3D, (Vector3d){root_direction.x, root_direction.y, 0.0f}}, &local))
    {
        return ZERO_VECTOR_3D;
    }
    Vector3d level = {local.direction.x, local.direction.y, 0.0f};
    float length = VectorMagnitude_3d(level);
    return (length > 1e-6f) ? VectorScale_3d(level, 1.0f / length) : ZERO_VECTOR_3D;
}
// Play mode's input is its own route chain (input_system.c), with the editor chain's handler shape. Each handler does one
// job and ignores `prior_result`: while playing, the player owns the whole frame. Every handler checks that play is still
// on, since the session handler may have left it.
InputRouteResult PlayerSystem_RouteSession(const InputFrame *input, InputRouteResult prior_result)
{
    (void)prior_result;
    if (!s_active)
    {
        return INPUT_ROUTE_IGNORED;
    }
    const bool ctrl = input && input->ctrl_down;
    if (IsKeyPressed(KEY_ESCAPE) || (ctrl && IsKeyPressed(KEY_P)))
    {
        PlayerSystem_Exit();
        return INPUT_ROUTE_HANDLED;
    }
    PlayerTarget target;
    if (!PlayerTarget_Find(s_body_id, &target))
    {
        SceneIO_SetStatus("The played body is gone");
        PlayerSystem_Exit();
        return INPUT_ROUTE_HANDLED;
    }
    // P (without Ctrl) runs or pauses the played body's world, as Space does a world in the editor.
    if (!ctrl && IsKeyPressed(KEY_P))
    {
        TogglePause(target.world);
        SceneIO_SetStatus(target.world->mode == RUNNING ? "World running" : "World paused");
    }
    return INPUT_ROUTE_HANDLED;
}
InputRouteResult PlayerSystem_RouteLook(const InputFrame *input, InputRouteResult prior_result)
{
    (void)prior_result;
    if (!s_active)
    {
        return INPUT_ROUTE_IGNORED;
    }
    // Mouse look. Moving the mouse right turns the view right (a smaller heading, see Camera_Heading) and down looks down.
    Vector2 delta = GetMouseDelta();
    if (s_skip_mouse)
    {
        delta = (Vector2){0.0f, 0.0f};
        s_skip_mouse = false;
    }
    // The base rate times the Look speed option (GRAPHICS tab).
    const float sensitivity = PLAYER_LOOK_SENSITIVITY * GraphicsSettings_Get()->look_speed;
    PlayerController_Look(&s_camera, -delta.x * sensitivity, -delta.y * sensitivity);
    // The wheel: up moves in toward the head (first person at 0), down out behind it.
    PlayerController_Zoom(&s_camera, input ? input->wheel_delta : 0.0f);
    return INPUT_ROUTE_HANDLED;
}
InputRouteResult PlayerSystem_RouteWalk(const InputFrame *input, InputRouteResult prior_result)
{
    (void)input;
    (void)prior_result;
    PlayerTarget target;
    if (!s_active || !PlayerTarget_Find(s_body_id, &target))
    {
        return INPUT_ROUTE_IGNORED;
    }
    // Walking: W, A, S, D along the heading and its right (in the body's world), eased toward the wanted level velocity.
    const Vector2d heading = PlayerController_Heading(&s_camera);
    const Vector2d right = {-heading.y, heading.x}; // Screen right (the heading turned a quarter turn clockwise)
    const Vector3d forward_local = LevelInWorld(target.world, heading);
    const Vector3d right_local = LevelInWorld(target.world, right);
    Vector3d wish = ZERO_VECTOR_3D;
    wish = VectorSum_3d(wish, VectorScale_3d(forward_local, (IsKeyDown(KEY_W) ? 1.0f : 0.0f) - (IsKeyDown(KEY_S) ? 1.0f : 0.0f)));
    wish = VectorSum_3d(wish, VectorScale_3d(right_local, (IsKeyDown(KEY_D) ? 1.0f : 0.0f) - (IsKeyDown(KEY_A) ? 1.0f : 0.0f)));
    const float wish_length = VectorMagnitude_3d(wish);
    if (wish_length > 1e-6f)
    {
        wish = VectorScale_3d(wish, GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_WALK_SPEED] / wish_length); // Diagonals no faster than straight
    }
    // Eased toward the wanted velocity, upright and facing the heading, with no spin (a 3D body or a 2D entity).
    PlayerTarget_Drive(&target, wish, forward_local, fminf(1.0f, PLAYER_WALK_RESPONSE * frame_counter.delta_time));
    return INPUT_ROUTE_HANDLED;
}
InputRouteResult PlayerSystem_RouteFire(const InputFrame *input, InputRouteResult prior_result)
{
    (void)prior_result;
    if (!s_active)
    {
        return INPUT_ROUTE_IGNORED;
    }
    // F or the left button: the played body's launcher fires along the view (Launcher_UserPointer), by its own fire mode
    // (one shot per pull, or repeating while held). Only the played body fires, not the rest of the selection.
    const LauncherTrigger trigger = {.pressed = IsKeyPressed(KEY_F) || (input && input->left_pressed),
                                     .held = IsKeyDown(KEY_F) || (input && input->left_down)};
    if (trigger.pressed || trigger.held)
    {
        Launcher_FireEntity(s_body_id, trigger);
    }
    return INPUT_ROUTE_HANDLED;
}
// How far the third-person arm may run from the rig's pivot, at most `wanted`: short of the floor, and in a 3D world of the
// first body or block a ray back along it meets (a 2D world's bodies and border do not stop it yet). The camera
// controller knows nothing of worlds, so this is measured here.
static float MeasureFreeArm(const PlayerTarget *target, const PlayerCameraRig *rig, float wanted)
{
    Ray3d back;
    if (!(wanted > 0.0f) || !World_RayToLocal(target->world, (Ray3d){rig->pivot, VectorScale_3d(rig->look, -1.0f)}, &back))
    {
        return 0.0f;
    }
    float allowed = wanted;
    if (target->world3d)
    {
        // Start the ray outside the body itself (the head is inside it). Its direction is not unit length in the
        // world, so t stays in root units: the body's reach is turned into root units by that length.
        const float scale = VectorMagnitude_3d(back.direction);
        const float start = (scale > 1e-6f) ? (target->reach + PLAYER_CAMERA_MARGIN) / scale : 0.0f;
        Ray3d outside = {VectorSum_3d(back.origin, VectorScale_3d(back.direction, start)), back.direction};
        float t = 0.0f;
        if (World3d_RayCast(target->world3d, outside, 0, &t) >= 0)
        {
            allowed = fminf(allowed, start + t - PLAYER_CAMERA_MARGIN);
        }
        // The world's border walls and its blocks (solid and absent cells), from the pivot itself (it is not in one).
        if (World3d_RayCastStatic(target->world3d, back, allowed + PLAYER_CAMERA_MARGIN, &t))
        {
            allowed = fminf(allowed, t - PLAYER_CAMERA_MARGIN);
        }
    }
    // The floor (the world's ground at height 0).
    if (back.direction.z < -1e-6f)
    {
        allowed = fminf(allowed, (PLAYER_FLOOR_CLEARANCE - back.origin.z) / back.direction.z);
    }
    return fmaxf(0.0f, allowed);
}
void PlayerSystem_PlaceCamera(void)
{
    if (!s_active)
    {
        return;
    }
    PlayerTarget target;
    if (!PlayerTarget_Find(s_body_id, &target))
    {
        return; // The next input frame leaves play mode
    }
    const PlayerCameraRig rig = CurrentRig(&target);
    PlayerController_Place(&s_camera, &rig, MeasureFreeArm(&target, &rig, s_camera.target_distance),
                           frame_counter.delta_time);
    s_hide_body = s_camera.shown_distance < target.reach * 1.5f;
}
void PlayerSystem_DrawCrosshair(void)
{
    if (!s_active || GraphicsSettings_Get()->tools[GRAPHICS_TOOL_PLAY_CROSSHAIR] < 0.5f)
    {
        return;
    }
    // A dot with a dark rim, so it reads on light and dark scenes, at the centre of the game viewport (where a shot goes).
    const Vector2d centre = {(game_viewport.pixel_origin.x + game_viewport.pixel_end.x) * 0.5f,
                             (game_viewport.pixel_origin.y + game_viewport.pixel_end.y) * 0.5f};
    Gfx2d_DrawCircle(centre, PLAYER_CROSSHAIR_RIM_PX, (ColourRgba){20, 30, 35, 200});
    Gfx2d_DrawCircle(centre, PLAYER_CROSSHAIR_DOT_PX, (ColourRgba){255, 255, 255, 230});
}
bool PlayerSystem_HidesBody(EntityId id)
{
    return s_active && id == s_body_id && s_hide_body;
}
