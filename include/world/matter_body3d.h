/**********************************************************************************************
*
MATTER BODY MODULE
*
A MATTER body is a 3D body that carries a MatterComponent (entities/matter.h): its cells (physics/matter_grid.h) are the
single source of truth, and everything physical about it is DERIVED from them in one place, MatterBody3d_Rebuild: its one
piece (the hull of the cells, MatterGrid_HullPiece), the mass (each cell a cube of its material's density), the centre
of mass and the inertia (from the cells, Matter_MassProperties). A body without the component is an ordinary PIECES
body.
*
COLLISION BY CELLS. A matter body collides with bodies, the floor and the walls by its cells (the cached collision boxes
of its grid's chunks, MatterGrid_ChunkBoxes; see world3d_collide.c), so its holes and dents collide as they are drawn. Its hull
piece serves what still needs a shape: the broad phase (widened to the cells' box), the world's blocks, shadows, ray
casts and picking (these see the dents filled).
*
Terminology: a "cell" is the world's grid cell; the object's units are MATTER CELLS. The "collider" is the body's pieces.
"Debris" is removed matter in flight. The "substance" is the matter's physical properties (entities/substance.h).
*
Every function that changes a body returns whether it did, and changes nothing when it refuses. None of them notes an
undo step: the callers that edit on the user's behalf do (Undo_NoteEdit).
*
**********************************************************************************************/
#ifndef MATTER_BODY3D_H
#define MATTER_BODY3D_H
#include <stdbool.h>
#include "entities/entity_id.h"
#include "physics/body3d.h"
struct World3d;
// Tuning of how impacts remove matter (the destruction step reads these; kept here so they are tuned in one place).
#define MATTER_HIT_MIN_SPEED 3.0f       // Closing speed (units per second) below which a touch is harmless
#define MATTER_SHATTER_GAIN 1.5f        // How much brittleness widens the damaged radius
#define MATTER_JAGGEDNESS 0.6f          // How rough the edge of a removed region is (scaled by brittleness)
#define MATTER_MAX_RADIUS_CELLS 12      // Largest removal radius, in matter cells
#define MATTER_LOOSE_MAX_NEIGHBOURS 3   // Face neighbours below which a cell is "loose" at zero cohesion
#define MATTER_DEBRIS_KICK 0.35f        // Outward speed given to debris, per unit of impact speed
#define MATTER_NUDGE_GRACE 2.0f         // Seconds a nudged body cannot be damaged
// Fragmentation: how the matter a break removes is split into pieces (MatterBody3d_RemoveInRadius). The removed region is
// cut into fragments whose size (world units, so a material breaks the same at any cell size) is
//     MATTER_FRAGMENT_SIZE * (0.25 + 1.5 * cohesion) * (1.25 - brittleness) / (1 + severity)
// at the break's centre, growing by up to MATTER_FRAGMENT_GROWTH times that towards the edge of its radius (fine near the
// hit, coarse further out), each varied by +-half the substance's variation. A fragment of fewer than 4 cells flies off
// as particles (one per cell, at most MATTER_MAX_PARTICLES a break, spread evenly; the rest are lost as dust), a larger
// one as a debris body (at most MATTER_MAX_DEBRIS_PER_BREAK a break; the rest go as particles).
#define MATTER_FRAGMENT_SIZE 0.4f      // Fragment size (world units) of the default substance under the mildest break
#define MATTER_FRAGMENT_GROWTH 2.0f    // How much larger fragments are at the edge of the break than at its centre
#define MATTER_IMPACT_SEVERITY 0.25f   // An impact's severity per multiple of MATTER_HIT_MIN_SPEED above it
#define MATTER_BLAST_SEVERITY 8.0f     // A blast's severity (it pulverises: mostly single cells, the odd chip)
// Make the matter body `body` (one with a MatterComponent) again from its cells: its hull piece, mass = density times
// matter volume (still 0 for a body whose mass was 0, so a static body stays static; the STATIC and PINNED flags work
// as before), then Body3d_MakeInPlace places the piece where the cells are and moves the position to the new centre of
// mass; the grid's origin is moved back by that shift so the cells stay where they were. Keeps the id, the
// colours, the flags and the velocities; the body is woken. False (the body unchanged) for a body with no matter
// component, no matter, or a collider that cannot be made.
bool MatterBody3d_Rebuild(Body3d *body);
// A matter body whose cells are all gone keeps the pieces it has of its own: it becomes an ordinary body of them, weighing
// what they weighed (each the density of the palette material it named; a static body stays static), and its matter
// component and grid go. False (nothing changed) when it has no pieces of its own or they cannot be made a body: it is
// then removed. A break that takes every cell calls it (MatterBody3d_RemoveInRadius).
bool MatterBody3d_KeepOwnPieces(Body3d *body);
// Make the matter body `body` again from `params`, whose pieces are its own pieces and its derived hull (as
// Body3d_ParamsOf gives them, edited): Body3d_MakeInPlace re-measures them from a new centre, the grid's origin follows it,
// and the rebuild (MatterBody3d_Rebuild) derives the hull and the mass from the cells and the pieces again. False (the body
// and the grid unchanged) when it cannot be made.
bool MatterBody3d_Reshape(Body3d *body, const Body3dParams *params);
// Pieces to Matter: give the body `id` a MatterComponent whose cells are those of its pieces at `cell_size` (a cell
// holds matter when its centre is inside any piece), and rebuild it. The substance starts as the default with its
// density set so the body's mass is unchanged (a body of mass 0 keeps the default density and stays static). A MESH
// component is removed (with a warning), since the cells are the body's look. False (nothing changed) for a body that
// is not a 3D body or is already matter, a cell size outside MATTER_MIN_CELL_SIZE .. MATTER_MAX_CELL_SIZE, a lattice
// of more than MATTER_MAX_CELLS cells, or no matter.
bool MatterBody3d_Convert(EntityId id, float cell_size);
// Matter to Pieces: make the body an ordinary one. It is first remade from its cells with the pieces it keeps
// (MatterGrid_BakePieces: up to BODY3D_MAX_PIECES boxes when they make the matter, else the hull) and the cells' mass,
// then its MatterComponent is removed (it no longer breaks). False for a body that is not matter.
bool MatterBody3d_BakeToPieces(EntityId id);
// Change the body's cell size on the fly: its grid is resampled (MatterGrid_Resample: finer by a whole ratio keeps the
// shape exactly, coarser loses detail by the half-volume rule) and the body rebuilt. False (nothing changed) for a body
// that is not matter, a size outside the range, or a result that is too large or has no matter.
bool MatterBody3d_SetCellSize(EntityId id, float cell_size);
// Paint the matter body `id` (painting changes materials only): every matter cell within `radius_cells` cells of the
// point `depth_cells` cells past the world-local `point` along the world-local `direction` (a pointer ray's, so depth
// reaches into the body, for a core) gets `material`. The body is rebuilt (its mass follows the densities) when any
// cell changed. With `surface_only` only cells on the surface are painted (MatterGrid_PaintSphere). Returns the cells
// changed (0: none, no such matter body, or a material past its palette).
int MatterBody3d_PaintAt(EntityId id, Vector3d point, Vector3d direction, float radius_cells, float depth_cells,
                       int material, bool surface_only);
// The surface where a contact at the world-local `point` touches `body`: the grip and bounce multipliers of the matter
// cell nearest the point (MatterBreak_StruckSubstance), so its friction and restitution there are its own times these.
// 1 and 1 for a body that is not matter.
void MatterBody3d_SurfaceAt(const Body3d *body, Vector3d point, float *out_grip, float *out_bounce);
// Knock matter off the body `id` of the 3D world `world`: every cell whose centre lies within `radius` of `centre`
// (world-local) goes, the edge roughened deterministically from the cell's index by the substance's brittleness
// (a brittle edge is ragged, so a scene replays the same), then cells the break leaves hanging loose by the substance's
// cohesion (one pass, no cascade). What is left is split into its 6-connected islands: the largest stays the body (same
// id; its collider, mass and centre are derived again), each other island of at least 4 cells becomes a new matter body
// with its own derived collider and mass, and one of 3 or fewer cells becomes particles. The removed matter is cut into
// fragments (see Fragmentation above; `severity` >= 0 makes them finer), laid out from a seed made of the body's break
// count and cell count, so the same break of the same body always comes apart the same way (variation 0 also ignores the
// break count). When the fragments would make more particles than a world keeps, they are made larger until they fit.
// A new body keeps the parent's pose, look, flags (except STATIC and PINNED, so a piece cut from an anchored wall falls)
// and velocity at its own centre; debris also flies away from `centre`, bent towards `outward` (a unit direction), at
// `kick` units per second. The body's break count goes up by one, and debris bodies carry it on. A body left with no
// cells is removed. Bodies of the world are added and removed here, so a Body3d pointer held by the caller is stale
// afterwards (fetch it again by id). Returns the number of cells removed (0 for a body that is not matter or a break that
// reached nothing).
int MatterBody3d_RemoveInRadius(struct World3d *world, EntityId id, Vector3d centre, float radius, Vector3d outward,
                              float kick, float severity);
// Break `world`'s volume (its own cells, world/world3d.h) in the sphere at `centre` of `radius` (world-local; one cell is
// a unit), as MatterBody3d_RemoveInRadius breaks a body: the same rules and fragments (debris bodies in the tiles'
// colours, particles), of the default substance. The volume is fixed terrain, so what is left stays where it is (a group
// cut off stays too). A floor-layer cell taken is taken from the 2D grid's solid cells as well (layer 0 mirrors them).
// Bodies are added here, so held Body3d pointers are stale afterwards. Returns the number of cells removed.
int MatterBody3d_BreakVolume(struct World3d *world, Vector3d centre, float radius, Vector3d outward, float kick,
                             float severity);
// Rebuild every body of `world` whose rebuild waited for the end of the matter system's hit loop (MatterDebrisStore's
// defer_rebuilds), each once, and empty the list. Bodies gone since are skipped.
void MatterBody3d_RebuildPending(struct World3d *world);
// Make the debris bodies and particles of the breaks of `world` deferred in earlier frames (a break leaves its removed
// matter for the next frame: matter_debris.h, DEFERRED FRAGMENTS), from copies of each parent as it stood at its break.
// Called by the matter system at the start of the world's update.
void MatterBody3d_FinishPending(struct World3d *world);
#endif // MATTER_BODY3D_H
