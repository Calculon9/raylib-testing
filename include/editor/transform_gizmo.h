/**********************************************************************************************
*
TRANSFORM GIZMO MODULE
*
The transform tool: handles drawn on the selection's primary object (a 2D entity or a 3D body) for moving and turning it
with the mouse, in both views. The toolbar button steps its mode OFF -> MOVE -> ROTATE -> OFF.
*
MOVE: an arrow along each of the world's x (red), y (green) and z (blue, up) axes, and a small square between x and y.
Dragging an arrow moves the object along that axis only; dragging the square moves it across the level plane. An
arrow seen end-on (shorter than a few pixels on screen, such as z under a flat camera) is not shown.
ROTATE: a ring about each axis (a 3D body: x, y and z; a 2D entity turns only about z, the up axis). Dragging a ring
turns the object about that axis through its centre by the angle the pointer sweeps round it.
Ctrl while dragging snaps: moves to whole quarters of a world unit, turns to 15 degrees.
*
Everything is worked in the object's world's local 3D space (x, y across, z up), the space both kinds share: a body's
position and a 2D entity's anchor and height. The pointer's ray is taken into that space (World3d_RayToLocal, which
places any world, 2D or 3D) and points are projected out of it (World3d_LocalToRootMatrix and Camera_ProjectPoint3d), so
the handles sit on the object in the 2D, 2.5D and 3D views alike. A body is moved and turned through CMD_MOVE_BODY3D
(held still while dragged, as a body drag); an entity through WorldSystem_PlaceEntity (its drag's path: bounds, space
map and stopped motion) with its rotation and height set as the Transform card sets them. The handles are sized to
stay about the same size on screen. The geometry editor's handles take precedence where both are shown.
*
**********************************************************************************************/
#ifndef TRANSFORM_GIZMO_H
#define TRANSFORM_GIZMO_H

#include "input/pointer_input.h"    // InputFrame
#include "input/drag_interaction.h" // InputRouteResult

// The transform tool's mode.
typedef enum TransformGizmoMode
{
    TRANSFORM_GIZMO_OFF = 0,
    TRANSFORM_GIZMO_MOVE,
    TRANSFORM_GIZMO_ROTATE,
    TRANSFORM_GIZMO_MODE_COUNT
} TransformGizmoMode;

// The current mode, and stepping it OFF -> MOVE -> ROTATE -> OFF (the toolbar button; a drag in progress is dropped).
TransformGizmoMode TransformGizmo_GetMode(void);
void TransformGizmo_CycleMode(void);

// The tool's input for one frame: a press on a handle grabs it (CAPTURED), holding drags it, the release lets it go
// (HANDLED). IGNORED when it is off, nothing is selected or the press is not on a handle, so selection and the other
// drags carry on as usual.
InputRouteResult TransformGizmo_Update(const InputFrame *input);

// Draw the handles on the selection's primary object (nothing while off or with nothing to transform). The handle
// under the pointer, or the one being dragged, is drawn yellow.
void TransformGizmo_Draw(void);

#endif // TRANSFORM_GIZMO_H
