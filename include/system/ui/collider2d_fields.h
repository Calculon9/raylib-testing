/**********************************************************************************************
*
COLLIDER 2D FIELDS MODULE
*
The 2D half of the COLLIDER tab's shared Collider pieces card (state_manager.xml, card "sm_pieces", one card for both
kinds), mirroring body3d_fields: the chosen piece of the selected entity's collider (physics/collider2d.h), bound by name
("sm.piece2d.<field>": size, offset, rotation) as query sources and write callbacks, plus the edits the chips, buttons
and the in-world tools make (ADD / REMOVE PIECE, the
shape chips, FIT PIECES TO OUTLINE, the transform tool's placing, the geometry editor's corner edits).
*
Every edit is made on a copy of the collider and applied only when it is accepted, so a refused edit changes nothing and
takes no undo step. An accepted edit is one undo step, rebuilds the entity's geometry (bounds, inertia), moves it in
the world's space map and wakes it. The entity's drawn look (its outline) is never touched.
*
**********************************************************************************************/
#ifndef COLLIDER2D_FIELDS_H
#define COLLIDER2D_FIELDS_H
#include <stdbool.h>
#include "physics/newtonoid.h"
#include "system/ui/ui_loader.h" // UIBinding
// The selection's primary 2D entity, or NULL when the primary is not one (or nothing is selected).
Newtonoid2d *Collider2dFields_SelectedEntity(void);
// Resolve a "sm.piece2d.*" binding name: piece_size, piece_offset and piece_rotation (degrees, relative to the entity).
// Any other name is UI_BIND_SRC_NONE.
UIBinding Collider2dFields_ResolveBinding(const char *binding_string);
// The Chosen row's text for the selected entity ("Piece 2 of 3: box"; "-" with nothing selected; no value for an entity
// without pieces). The shared card's "sm.collider.piece" binding uses it for a 2D entity (Body3dFields_Query for a body).
BindingValue Collider2dFields_QueryPiece(void);
// The chosen piece of the selected entity on the COLLIDER tab (0 .. piece_count - 1), and choosing one (kept for
// whichever entity is selected, clamped to its pieces when read).
int Collider2dFields_SelectedPiece(const Newtonoid2d *entity);
void Collider2dFields_SelectPiece(int index);
// PIECE EDITING with the mouse: while the COLLIDER tab is open, the selected entity's chosen piece is the one the
// transform tool and geometry editor work on (and is drawn in the bright collider colour). Its index for `entity` when
// `entity` is the selected entity and the COLLIDER tab is open; else -1 (the tools work on the whole entity, the
// geometry editor on its outline).
int Collider2dFields_ActivePiece(const Newtonoid2d *entity);
// Piece `piece` of `entity` as it stands in the world: its centre and its turn (the entity's rotation plus its own).
// False when the piece is out of range.
bool Collider2dFields_PieceWorldPose(const Newtonoid2d *entity, int piece, Vector2d *out_centre, float *out_angle);
// The full size of piece `piece` along its own axes (twice its half-extents; a polygon's is twice its reach).
Vector2d Collider2dFields_PieceSize(const Newtonoid2d *entity, int piece);
// A world point in the entity's own unturned axes, from its anchor.
Vector2d Collider2dFields_EntityLocalPoint(const Newtonoid2d *entity, Vector2d world_point);
// Place piece `piece` with its centre at `centre` (world), turned to `world_angle` (radians, in the world) and sized
// `size` (its own axes, as Collider2dFields_PieceSize); the other pieces stay where they are, and the entity's motion
// stops (a drag holds it still). Everything is absolute, so a drag can set it from the grab each frame without
// drifting. False (the collider unchanged) for a piece out of range or a size that is refused.
bool Collider2dFields_PlacePiece(Newtonoid2d *entity, int piece, Vector2d centre, float world_angle, Vector2d size);
// Change the selected entity's chosen piece to `shape`, keeping its place and about its size.
bool Collider2dFields_SetPieceShape(Piece2dShape shape);
// Add a small box piece just beyond the selected entity's +x side and choose it; remove the chosen piece (an entity
// keeps at least one). False when there is no room, nothing to remove or no selected entity.
bool Collider2dFields_AddPiece(void);
bool Collider2dFields_RemovePiece(void);
// FIT PIECES TO OUTLINE: drop the edited pieces and follow the outline again (as a freshly made entity does).
bool Collider2dFields_FitToOutline(void);
// CORNER EDITING of a POLYGON piece `piece` of `entity` (positions in the piece's own axes, from its centre), each
// holding the entity still. Refused (false, nothing changed) when the result would not be convex, or on a full pool or
// an outline of fewer than three corners.
bool Collider2dFields_SetPolygonPoint(Newtonoid2d *entity, int piece, int point, Vector2d position);
bool Collider2dFields_InsertPolygonPoint(Newtonoid2d *entity, int piece, int after_point, Vector2d position);
bool Collider2dFields_RemovePolygonPoint(Newtonoid2d *entity, int piece, int point);
// For the outline editors: shift every custom piece by `delta` (the anchor moved under the outline) so the pieces stay
// where they are in the world. No undo step, rebuild or remap (the caller's own edit does those). Does nothing to a
// collider that follows the outline.
void Collider2dFields_KeepPiecesInPlace(Newtonoid2d *entity, Vector2d delta);
#endif // COLLIDER2D_FIELDS_H
