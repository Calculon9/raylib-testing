/**********************************************************************************************
*
PLAYER SYSTEM MODULE
*
Play mode: the user takes control of a moving 3D body ("possesses" it) and sees the scene through a player camera.
Entered with the toolbar's play button or Ctrl+P on the selected body; left with Esc or Ctrl+P. Entering does not run
the world: a paused world stays paused (and the player cannot move until it runs).
*
While playing the mouse is captured (raylib's DisableCursor) and the editor's input is switched off: the route chain is
skipped (UpdateInputSystem calls this module and ticks the simulation instead), and the editor's overlays, handles and
selection outlines are not drawn.
- Mouse look turns the view: left and right turn the heading, up and down tilt it, from nearly straight down to 80
  degrees above level (CAMERA_EYE_MAX_TILT).
- W, A, S, D walk along the ground relative to the heading. The body's level velocity is eased toward the wanted one,
  its own fall (gravity) left as it is, so it still collides, slides and drops as a body. It is kept upright and turned to
  face the heading (its +y, a y-up mesh's forward), with no spin.
- The mouse wheel moves the camera between first person (at the head, distance 0) and third person (up to
  PLAYER_MAX_DISTANCE behind and above it along the view). In third person a ray back from the head keeps the camera in
  front of other bodies, the world's border walls and blocks, and above the floor; while the camera is inside or just
  behind the head the body is not drawn.
- P runs or pauses the played body's world (as Space does in the editor).
- The look speed is the GRAPHICS tab's Look speed option (GraphicsSettings.look_speed, saved in settings.json).
*
The camera is the universe camera placed as an eye (Camera_PlaceEye) each frame after the simulation, with a fixed field
of view. The editor's camera is saved on entry and put back on exit, so the editor view is as it was. Nothing of play
mode is saved in the scene.
*
**********************************************************************************************/
#ifndef PLAYER_SYSTEM_H
#define PLAYER_SYSTEM_H

#include <stdbool.h>

#include "entities/entity_id.h"  // EntityId
#include "input/pointer_input.h" // InputFrame

// Furthest the third-person camera sits behind the head (source units).
#define PLAYER_MAX_DISTANCE 12.0f

// Whether play mode is on.
bool PlayerSystem_IsActive(void);

// Enter play mode on the selection's primary 3D body, or leave it when it is on. A body that cannot move (static,
// pinned) or no 3D body selected is refused with a status line.
void PlayerSystem_Toggle(void);

// Leave play mode (nothing when it is off): the cursor is released and the editor's camera put back.
void PlayerSystem_Exit(void);

// One play-mode frame's input, before the simulation: Esc / Ctrl+P leave, the mouse turns the view, the wheel moves the
// camera in and out, and W, A, S, D set the body's walking velocity.
void PlayerSystem_UpdateInput(const InputFrame *input);

// Place the camera on the played body after the simulation has moved it (nothing when play mode is off).
void PlayerSystem_PlaceCamera(void);

// Whether body `id` is the played one with the camera inside or right behind its head, so it is not drawn.
bool PlayerSystem_HidesBody(EntityId id);

#endif // PLAYER_SYSTEM_H
