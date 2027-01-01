/**********************************************************************************************
*
BODY 3D FIELDS MODULE
*
The Entity Manager's fields of the selected 3D body (world/world3d.h): query sources and write callbacks keyed by
Body3dField, so each frame shows the body's live values and an edit is applied to the body at once. The body is the
selection's primary entity when that is a 3D body. Editing the size, mass or a material works the mass properties out
again (Body3d_Make on Body3d_ParamsOf); editing the position or a velocity sets it directly. Every edit wakes the body.
The fields a 2D body also has (mass, velocity, look, ...) are reached through the shared "sm.entity.*" names
(entity_fields.h), which call Query / Write here for a body; the rest are bound by name ("sm.body3d.<field>").
*
**********************************************************************************************/
#ifndef BODY3D_FIELDS_H
#define BODY3D_FIELDS_H

#include <stdbool.h>
#include "physics/body3d.h"
#include "system/ui/ui_loader.h" // UIBinding

// The fields of a 3D body, as binding keys.
typedef enum Body3dField
{
    BODY3D_FIELD_SHAPE = 0,
    BODY3D_FIELD_SIZE,
    BODY3D_FIELD_POS,
    BODY3D_FIELD_ROTATION, // The orientation as turns about x, y and z in degrees (Quaternion_ToTurns)
    BODY3D_FIELD_VEL,
    BODY3D_FIELD_ANG_VEL,
    BODY3D_FIELD_MASS,
    BODY3D_FIELD_RESTITUTION,
    BODY3D_FIELD_FRICTION,
    BODY3D_FIELD_STATE,
    BODY3D_FIELD_FILL,     // LOOK: the fill colour as text ("#RRGGBB" or a name, Colour_ParseText)
    BODY3D_FIELD_LINE,     // LOOK: the edge colour
    BODY3D_FIELD_EMISSIVE, // LOOK: the glow, 0 .. BODY2D_MAX_EMISSIVE
    BODY3D_FIELD_GRAVITY_SCALE, // How strongly gravity pulls it (as a 2D body's Grav. scale)
    BODY3D_FIELD_LINE_WIDTH,    // LOOK: its outline width in pixels, 0 .. OUTLINE_MAX_LINE_WIDTH
    BODY3D_FIELD_PIECE,         // COLLIDER tab: which piece is chosen, and its shape ("Piece 2 of 3: box")
    BODY3D_FIELD_PIECE_SIZE,    // The chosen piece's size (as the body's Size for a single shape)
    BODY3D_FIELD_PIECE_OFFSET,  // Its centre in the body's axes, from the centre of mass
    BODY3D_FIELD_PIECE_ROTATION, // Its turn in the body, in degrees (as Rotation)
    BODY3D_FIELD_CORNER         // COLLIDER tab: corner i of a convex chosen piece is key BODY3D_FIELD_CORNER + i
} Body3dField;

// The selection's primary 3D body, or NULL when the primary is not one (or nothing is selected).
Body3d *Body3dFields_SelectedBody(void);

// Read / write one field of the selected body by its Body3dField key (a BindingQueryFn / BindingSinkFn pair). The query
// is BIND_NONE without a selected body; the write is false (the field reverts) for a wrong type, an invalid value, a
// read-only field, a matter body's derived field or no body.
BindingValue Body3dFields_Query(int key);
bool Body3dFields_Write(int key, BindingValue value);

// Resolve a "sm.body3d.*" binding name (the fields only a 3D body has): shape, size, rotation, ang_vel, state, and the
// COLLIDER tab's chosen piece: piece (read-only), piece_size, piece_offset, piece_rotation, and corner0 .. corner23 (a
// convex chosen piece's corners). Any other name is UI_BIND_SRC_NONE.
UIBinding Body3dFields_ResolveBinding(const char *binding_string);

// Give `body` the full size `size` (as its Size field: a box's extents, a sphere's diameter from x, a hull's footprint
// reach across x and y and its height), working its mass properties out again. False (the body unchanged) for a size
// that is not positive.
bool Body3dFields_Resize(Body3d *body, Vector3d size);

// Make `body` again from `params` in place (Body3d_MakeInPlace: each piece lands where the params put it in the
// world), keeping its id and its components' effects; its render mesh's offset is moved by the shift of its centre of
// mass, so the mesh stays where it was drawn. False (the body unchanged) when the params are refused. For edits that
// reshape a body's pieces (the COLLIDER tab, the footprint editor, fitting pieces to a mesh).
bool Body3dFields_RebuildInPlace(Body3d *body, const Body3dParams *params);

// The chosen piece of `body` on the COLLIDER tab (0 .. piece_count - 1; the footprint editor edits it), and choosing
// one (kept for whichever body is selected, clamped to its pieces when read).
int Body3dFields_SelectedPiece(const Body3d *body);
void Body3dFields_SelectPiece(int index);
// PIECE EDITING with the mouse: while the COLLIDER tab is open, the selected body's chosen piece is the one the
// transform tool works on (and is drawn in the bright collider colour). Its index for `body` when `body` is the selected
// body, the COLLIDER tab is open and the body is not matter (whose pieces come from its cells); else -1 (the tool works
// on the whole object).
int Body3dFields_ActivePiece(const Body3d *body);
// The full size of `body` along its own axes (its Size field), and of piece `piece` along the piece's own axes (the
// piece Size field).
Vector3d Body3dFields_BodySize(const Body3d *body);
Vector3d Body3dFields_PieceSize(const Body3d *body, int piece);
// Place piece `piece` of `body` with its centre at `centre` (world-local), turned to `orientation` (in the world) and
// with size `size` (its own axes, as Body3dFields_PieceSize), rebuilding the body in place with its motion stopped: the
// other pieces stay where they are in the world. Everything is absolute, so a drag can set it from the grab each frame
// without drifting. False (the body unchanged) for a matter body, a piece out of range or a size that is refused.
bool Body3dFields_PlacePiece(Body3d *body, int piece, Vector3d centre, Quaternion3d orientation, Vector3d size);

// Change the selected body's chosen piece to `shape`, sized from its current size (a ball round its largest half
// size, a box round it, a hull of a box's four corners or a ball's 12-sided outline). False without a selected body.
bool Body3dFields_SetPieceShape(Body3dShape shape);

// Add a small box piece just beyond the selected body's +x side and choose it; remove the chosen piece (a body keeps
// at least one). The other pieces stay where they are in the world. False when there is no room, nothing to remove or
// no selected body.
bool Body3dFields_AddPiece(void);
bool Body3dFields_RemovePiece(void);
// A matter body's own piece weighs the density of a palette material. The material (1 ..) of the chosen piece, or 0 when
// the selection is not a matter body or its chosen piece is the derived hull (which has none); and set it (the body is
// rebuilt for its new mass). False for a material the palette does not have.
int Body3dFields_PieceMaterial(void);
bool Body3dFields_SetPieceMaterial(int material);

// CORNER EDITING of a convex piece (the COLLIDER tab's Corners card and the in-world corner handles).
// The chosen corner (the last one dragged or typed; REMOVE CORNER removes it), and choosing one.
int Body3dFields_SelectedCorner(void);
void Body3dFields_SelectCorner(int index);

// Move corner `corner` of convex piece `piece` of `body` to `point` (the piece's own axes, from its centre), rebuilding
// the body in place with its motion stopped. Refused (false, the body unchanged) when the corner would stop being a
// true corner of the solid (dragged inside it or onto another corner) or the solid would lose its volume, so a corner
// never drops out or renumbers while it is edited.
bool Body3dFields_SetCorner(Body3d *body, int piece, int corner, Vector3d point);

// Add a corner to the selected body's convex chosen piece just outside the middle of its largest face (and choose
// it), or remove its chosen corner (a solid keeps at least four). Refused when that would leave a corner inside the
// rest, there is no room, or the chosen piece is not convex.
bool Body3dFields_AddCorner(void);
bool Body3dFields_RemoveCorner(void);
// The same for any convex piece `piece` of `body` (the in-world handles): add a corner at `point` (the piece's own
// axes, on or near its surface), pulled just outside the face it lies on, and choose it, giving its index (-1 when
// refused); or remove corner `corner` (false when refused, as above).
int Body3dFields_AddCornerAt(Body3d *body, int piece, Vector3d point);
bool Body3dFields_RemoveCornerAt(Body3d *body, int piece, int corner);

#endif // BODY3D_FIELDS_H
