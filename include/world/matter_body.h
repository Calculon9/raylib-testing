/**********************************************************************************************
*
MATTER BODY MODULE
*
A MATTER body is a 3D body that carries a MatterComponent (entities/matter.h): its cells (physics/matter_grid.h) are the
single source of truth, and everything physical about it is DERIVED from them in one place, MatterBody_Rebuild: the
collider (the body's pieces, made from the cells), the mass (density times the volume of the matter), the centre of mass
and the inertia (worked out by Body3d_MakeInPlace from those pieces). The solver, contacts, sleeping, ray casts and
shadows therefore see an ordinary body and need no change. A body without the component is an ordinary PIECES body.
*
Terminology: a "cell" is the world's grid cell; the object's units are MATTER CELLS. The "collider" is the body's pieces.
"Debris" is removed matter in flight. The "substance" is the matter's physical properties (entities/substance.h).
*
Every function that changes a body returns whether it did, and changes nothing when it refuses. None of them notes an
undo step: the callers that edit on the user's behalf do (Undo_NoteEdit).
*
ACCEPTED APPROXIMATION. Matter too ragged for BODY3D_MAX_PIECES boxes gets ONE convex piece (the hull of its extreme
corners). The body's mass is still exact (density times cells), but its centre of mass and inertia then come from the
hull's volume, not the cells'.
*
**********************************************************************************************/
#ifndef MATTER_BODY_H
#define MATTER_BODY_H
#include <stdbool.h>
#include "entities/entity_id.h"
#include "physics/body3d.h"
// Tuning of how impacts remove matter (the destruction step reads these; kept here so they are tuned in one place).
#define MATTER_HIT_MIN_SPEED 3.0f       // Closing speed (units per second) below which a touch is harmless
#define MATTER_SHATTER_GAIN 1.5f        // How much brittleness widens the damaged radius
#define MATTER_JAGGEDNESS 0.6f          // How rough the edge of a removed region is (scaled by brittleness)
#define MATTER_MAX_RADIUS_CELLS 12      // Largest removal radius, in matter cells
#define MATTER_LOOSE_MAX_NEIGHBOURS 3   // Face neighbours below which a cell is "loose" at zero cohesion
#define MATTER_DEBRIS_KICK 0.35f        // Outward speed given to debris, per unit of impact speed
#define MATTER_NUDGE_GRACE 2.0f         // Seconds a nudged body cannot be damaged
// Make the matter body `body` (one with a MatterComponent) again from its cells: pieces from the grid, mass = density
// times matter volume (still 0 for a body whose mass was 0, so a static body stays static; the STATIC and PINNED flags
// work as before), then Body3d_MakeInPlace places the pieces where the cells are and moves the position to the new
// centre of mass; the grid's origin is moved back by that shift so the cells stay where they were. Keeps the id, the
// colours, the flags and the velocities; the body is woken. False (the body unchanged) for a body with no matter
// component, no matter, or a collider that cannot be made.
bool MatterBody_Rebuild(Body3d *body);
// Pieces to Matter: give the body `id` a MatterComponent whose cells are those of its pieces at `cell_size` (a cell
// holds matter when its centre is inside any piece), and rebuild it. The substance starts as the default with its
// density set so the body's mass is unchanged (a body of mass 0 keeps the default density and stays static). A MESH
// component is removed (with a warning), since the cells are the body's look. False (nothing changed) for a body that
// is not a 3D body or is already matter, a cell size outside MATTER_MIN_CELL_SIZE .. MATTER_MAX_CELL_SIZE, a lattice
// of more than MATTER_MAX_CELLS cells, or no matter.
bool MatterBody_Convert(EntityId id, float cell_size);
// Matter to Pieces: remove the body's MatterComponent. The collider derived from the cells stays as the body's own
// (fixed) pieces. False for a body that is not matter.
bool MatterBody_BakeToPieces(EntityId id);
// Change the body's cell size on the fly: its grid is resampled (MatterGrid_Resample: finer by a whole ratio keeps the
// shape exactly, coarser loses detail by the half-volume rule) and the body rebuilt. False (nothing changed) for a body
// that is not matter, a size outside the range, or a result that is too large or has no matter.
bool MatterBody_SetCellSize(EntityId id, float cell_size);
#endif // MATTER_BODY_H
