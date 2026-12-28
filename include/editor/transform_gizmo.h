/**********************************************************************************************
*
TRANSFORM GIZMO MODULE
*
The transform tool: handles drawn on the selection's primary object (a 2D body or a 3D body) for moving and turning it
with the mouse, in both views. The toolbar button steps its mode OFF -> MOVE -> ROTATE -> SCALE -> OFF.
*
MOVE: an arrow along each of the world's x (red), y (green) and z (blue, up) axes, and a small square between x and y.
Dragging an arrow moves the object along that axis only; dragging the square moves it across the level plane. An
arrow seen end-on (shorter than a few pixels on screen, such as z under a flat camera) is not shown.
ROTATE: a ring about each axis (a 3D body: x, y and z; a 2D body turns only about z, the up axis). Dragging a ring
turns the object about that axis through its centre by the angle the pointer sweeps round it.
SCALE: a line along each of the object's own axes ending in a square, and a square at the centre. Dragging an axis
square stretches the object along that axis by the ratio of the pointer's distance along it to the grab's; dragging
the centre square scales it evenly (one handle length right or up doubles it, left or down shrinks it). The handles
always follow the object's own axes (a size or outline is only stretched along them). A 3D body is resized as its Size
field resizes it (a ball always evenly); a 2D body's outline is scaled about its anchor (its mass kept, its inertia
following the new shape), and its z handle, shown only when it has an extrusion, scales the extrusion's height. Every
selected object in the primary's world is scaled, each along its own matching axes, and their centres spread out or
draw in about the primary's along the handles' axes, so a group scales as one.
Ctrl while dragging snaps, by default to quarters of a world unit, 15 degrees and tenths; the steps, and a SNAP option that snaps
always (Ctrl then turns it off), are in the options card opened by a right click on the toolbar button (TOOL_OPTIONS_TRANSFORM).
Esc or a right click while dragging cancels the drag: every object goes back to the grab (CancelDrag) and the drag's undo step is
dropped (Undo_CancelGesture).
MEDIAN (an option): the handles, and so the pivot of a turn or scale, sit at the median of the selection instead of the primary.
PIECE EDITING: while the Entity Manager's COLLIDER tab is open, the tool works on the selected object's chosen collider
piece (Body3dFields_ActivePiece / Collider2dFields_ActivePiece, drawn in the bright collider colour of
world/collider_view.h) instead of the whole object: a move or turn places the piece within the object and a scale
resizes it (Body3dFields_PlacePiece / Collider2dFields_PlacePiece), the other pieces staying where they are. LOCAL axes
are the piece's own. Choosing the piece is the selection gesture's (a click on the selected object, or Alt+click;
Target_PickPieceAtPixel, universe_system.c), with the tool on or off. The rest of the selection is not carried.
L switches the handles between WORLD axes and the primary object's LOCAL axes (an arrow then moves along the object's
own x, y or z, a ring turns it about its own axis, and the square moves it across its own x-y plane).
SEVERAL OBJECTS: the handles sit on the selection's primary object, and a drag carries every other selected entity or
body in the same world along (up to GIZMO_MAX_MEMBERS): a move shifts them all by the same offset, a turn swings them
all round the primary's centre and turns each by the same amount (a 2D body only turns about the up axis; about x or
y it is only swung round). Selected objects in other worlds are left where they are.
*
Everything is worked in the object's world's local 3D space (x, y across, z up), the space both kinds share: a body's
position and a 2D body's anchor and height. The pointer's ray is taken into that space (World3d_RayToLocal, which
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
    TRANSFORM_GIZMO_SCALE,
    TRANSFORM_GIZMO_MODE_COUNT
} TransformGizmoMode;

// The current mode, and stepping it OFF -> MOVE -> ROTATE -> SCALE -> OFF (the toolbar button; a drag in progress is
// dropped).
TransformGizmoMode TransformGizmo_GetMode(void);
void TransformGizmo_CycleMode(void);

// The handles' space: WORLD (the world's x, y and z; the default) or LOCAL (the primary object's own axes: a body's
// turned axes, a 2D body's turn about z). L switches it while the tool is on (not mid-drag).
bool TransformGizmo_IsLocal(void);
void TransformGizmo_ToggleSpace(void);

// The tool's input for one frame: a press on a handle grabs it (CAPTURED), holding drags it, the release lets it go
// (HANDLED). IGNORED when it is off, nothing is selected or the press is not on a handle, so selection (which also
// chooses pieces) and the other drags carry on as usual.
InputRouteResult TransformGizmo_Update(const InputFrame *input);
// True while a handle is being dragged. Esc or a right click then cancels the drag (everything goes back to the grab, and the
// right click opens no menu).
bool TransformGizmo_IsDragging(void);

// Draw the handles on the selection's primary object (nothing while off or with nothing to transform). The handle
// under the pointer, or the one being dragged, is drawn yellow.
void TransformGizmo_Draw(void);

#endif // TRANSFORM_GIZMO_H
