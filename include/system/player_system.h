/**********************************************************************************************
*
PLAYER SYSTEM MODULE
*
Play mode: the user takes control of a moving body, a 3D body or a 2D entity ("possesses" it; see system/player_target.h) and sees the scene through a player camera.
Entered with the toolbar's play button or Ctrl+P on the selected body; left with Esc or Ctrl+P. Entering does not run
the world: a paused world stays paused (and the player cannot move until it runs).
*
While playing the mouse is captured (raylib's DisableCursor) and the editor's input is switched off: the route chain is
skipped (UpdateInputSystem calls this module and ticks the simulation instead), and the editor's overlays, handles and
selection outlines are not drawn.
- Mouse look turns the view: left and right turn the heading, up and down tilt it. The view and the camera arm belong to
  a PlayerCameraController (camera/player_camera_controller.h); this module reads the mouse and keys and gives it the
  turns. In first person the tilt runs from nearly straight down to 80 degrees above level, in third person up to 30.
- W, A, S, D walk along the ground relative to the heading. The body's level velocity is eased toward the wanted one,
  its own fall (gravity) left as it is, so it still collides, slides and drops as a body. It is kept upright and turned to
  face the heading (its +x, the engine's forward), with no spin.
- The mouse wheel moves the camera between first person (at the head, distance 0) and third person (up to
  PLAYER_CAMERA_MAX_DISTANCE behind and above it along the view). In third person a ray back from the pivot keeps the
  camera in front of other bodies, the world's border walls and blocks, and above the floor (measured here, since the
  camera controller knows nothing of worlds); while the camera is inside or just behind the head the body is not drawn.
- P runs or pauses the played body's world (as Space does in the editor).
- The look speed is the GRAPHICS tab's Look speed option (GraphicsSettings.look_speed, saved in settings.json).
*
The camera is the universe camera placed as an eye (PlayerController_Place, through Camera_PlaceEye) each frame after
the simulation, with a fixed field of view. The editor's camera is saved on entry and put back on exit, so the editor view is as it was. Nothing of play
mode is saved in the scene.
*
**********************************************************************************************/
#ifndef PLAYER_SYSTEM_H
#define PLAYER_SYSTEM_H

#include <stdbool.h>

#include "entities/entity_id.h"  // EntityId
#include "input/drag_interaction.h" // InputRouteResult
#include "input/pointer_input.h" // InputFrame
#include "math/cvectors3d.h"   // Ray3d

typedef struct World World;

// The camera the next Play starts in (the wheel then moves it freely while playing).
typedef enum PlayerView
{
    PLAYER_VIEW_FIRST_PERSON = 0, // At the head (distance 0)
    PLAYER_VIEW_THIRD_PERSON,     // The profile's camera distance behind the pivot
    PLAYER_VIEW_COUNT
} PlayerView;
// Whether play mode is on.
bool PlayerSystem_IsActive(void);
// The view the next Play starts in, and a step through the views (+1 forward, -1 back, wrapping). It is the play profile's
// perspective (GRAPHICS_TOOL_PLAY_THIRD_PERSON, set from the Play button's options card and saved in settings.json), so it
// holds from one Play to the next.
PlayerView PlayerSystem_GetView(void);
void PlayerSystem_CycleView(int direction);

// Enter play mode on the selection's primary body (3D or 2D), or leave it when it is on. A body that cannot move (static,
// pinned) or no body selected is refused with a status line.
void PlayerSystem_Toggle(void);

// Leave play mode (nothing when it is off): the cursor is released and the editor's camera put back.
void PlayerSystem_Exit(void);

// Play mode's input handlers, run in order by input_system.c's play route chain (the editor's handler shape; each ignores the
// result before it, as the player owns the frame). Session: Esc / Ctrl+P leave, P runs or pauses the world. Look: the mouse
// turns the view and the wheel moves the camera in and out. Walk: W, A, S, D set the body's walking velocity. Fire: F or the
// left button fires the played body's launcher.
InputRouteResult PlayerSystem_RouteSession(const InputFrame *input, InputRouteResult prior_result);
InputRouteResult PlayerSystem_RouteLook(const InputFrame *input, InputRouteResult prior_result);
InputRouteResult PlayerSystem_RouteWalk(const InputFrame *input, InputRouteResult prior_result);
InputRouteResult PlayerSystem_RouteFire(const InputFrame *input, InputRouteResult prior_result);
// Place the camera on the played body after the simulation has moved it (nothing when play mode is off).
void PlayerSystem_PlaceCamera(void);

// The view's ray through the crosshair, in `world`'s local space: from the eye (the head, drawn back along the view in
// third person) along the view's look direction, for the launcher's pointer. False when play mode is off.
bool PlayerSystem_AimRay(const World *world, Ray3d *out_ray);
// Whether the editor's gizmos (the toolbar's axes, hull, AABB, collisions and cells, and the launcher aim arrow) are hidden:
// play mode is on and the play profile does not keep them (GRAPHICS_TOOL_PLAY_GIZMOS). Selection outlines and handles stay
// hidden in play mode whatever the profile says (test PlayerSystem_IsActive for those).
bool PlayerSystem_HidesGizmos(void);
// Draw the play crosshair (nothing when play mode is off or the profile turns it off): a dot at the centre of the game
// viewport, over the 3D view. Called by the universe renderer after the worlds.
void PlayerSystem_DrawCrosshair(void);
// Whether body `id` is the played one with the camera inside or right behind its head, so it is not drawn.
bool PlayerSystem_HidesBody(EntityId id);

#endif // PLAYER_SYSTEM_H
