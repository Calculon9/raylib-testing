/**********************************************************************************************
*
MATTER ENTITY MODULE
*
A 2D MATTER entity is a 2D entity (Newtonoid2d) that carries a MatterComponent (entities/matter.h), the 2D counterpart
of a 3D matter body (world/matter_body.h). Its cells are a MatterGrid ONE cell deep (dim_z == 1): cell (x, y) is the
square from origin + (x, y) * cell_size, in the entity's own unturned axes measured from its anchor, and each cell is a
cube of matter (so a 2D and a 3D body of the same substance and cell size weigh alike).
*
The cells are the single source of truth: MatterEntity_Rebuild derives from them, in one place,
- the COLLIDER PIECES (custom, so they never refit to the outline): ONE convex POLYGON piece, the hull of the matter's
  extreme corners in 16 directions. Against other entities the matter collides by its CELLS (the cached collision
  boxes of its grid's chunks, MatterGrid_ChunkBoxes, as rectangles; see world2d_physics.c), so its holes and dents collide
  as they are drawn. The hull serves the container walls, the world's solid cells and the broad phase;
- the OUTLINE (the look: drawing, picking, lighting and the light map): the traced outer boundary of the cells, its
  straight runs merged, or the same 16-direction hull when the boundary needs more than MAX_SHAPE_VERTICES corners;
- the MASS (density times the cells' volume; a static entity of mass 0 stays static) and the inertia (from the pieces);
- the ANCHOR, moved to the cells' centre (the grid's origin moves back by the same amount, so nothing moves in the
  world), since a 2D entity turns about its anchor.
The physics, contacts and drawing therefore see an ordinary entity. Saving needs no special case: the outline, the
custom pieces and the mass are saved with the entity and the cells with its component, so a loaded matter entity is
already consistent.
*
Every function returns whether it changed the entity and changes nothing when it refuses. None notes an undo step.
*
**********************************************************************************************/
#ifndef MATTER_ENTITY_H
#define MATTER_ENTITY_H

#include <stdbool.h>
#include "entities/entity_id.h"
#include "math/cvectors.h" // Vector2d

struct World;
struct World2d;
struct MatterDebrisStore;
typedef struct Newtonoid2d Newtonoid2d;
typedef struct MatterGrid MatterGrid; // Same typedefs as physics/matter_grid.h and physics/collider2d.h (allowed in C11)
typedef struct Collider2d Collider2d;
// The collider piece of one-deep cells (see the module comment): the hull of the matter (its extreme corners in 16
// directions, about their area centroid) as one convex POLYGON piece, written to `out` as a custom collider in the
// grid's frame. False when it spans no area or the limits refuse it. The 2D counterpart of MatterGrid_HullPiece.
bool MatterEntity_HullCollider(const MatterGrid *grid, Collider2d *out);

// The 2D matter entity `id` and its world, or NULL (the id is not a 2D entity with a MatterComponent).
Newtonoid2d *MatterEntity_Get(EntityId id, struct World2d **out_world);

// Derive `entity`'s collider, outline, mass and anchor from its cells (see the module comment), keeping its motion.
// False (the entity unchanged) without a matter component, without matter, or for a shape that cannot be made.
bool MatterEntity_Rebuild(struct World2d *world, Newtonoid2d *entity);
// Set `entity`'s mass and turning resistance from its cells' densities (as the rebuild does) without reshaping it, for
// an entity whose collider and anchor are already the cells' (a loaded one, whose saved collider carries a uniform
// inertia). False without a matter component or matter.
bool MatterEntity_RefreshMass(Newtonoid2d *entity);

// Pieces to Matter for a 2D entity: cells of `cell_size` over its collider pieces (a cell holds matter when its centre
// is inside a piece), the default substance with the density that keeps the mass (a mass-0 entity keeps the default),
// then a rebuild. False (nothing changed) for an id that is not a 2D entity or is already matter, a size outside
// MATTER_MIN_CELL_SIZE .. MATTER_MAX_CELL_SIZE, more than MATTER_MAX_CELLS cells, or no matter.
bool MatterEntity_Convert(EntityId id, float cell_size);

// Matter to Pieces: make the entity an ordinary one. It is first rebuilt from its cells with the pieces it keeps (up to
// MAX_COLLIDER_PIECES boxes when they make the matter, else the hull), then the component is removed (it no longer
// breaks); the outline stays the entity's own. False when not matter.
bool MatterEntity_BakeToPieces(EntityId id);

// Change the cell size: the cells are resampled by area (a new cell holds matter when old matter covers at least half
// of it) and the entity rebuilt. False (nothing changed) when not matter, for a size outside the range, or a result
// that is too large or has no matter.
bool MatterEntity_SetCellSize(EntityId id, float cell_size);
// Paint the 2D matter entity `id` (materials only): every matter cell within `radius_cells` cells of the world-frame
// `point` gets `material` (a 2D grid is one cell deep, so there is no depth). The entity is rebuilt (its mass and
// turning point follow the densities) when any cell changed. With `surface_only` only the cells on the outline's edge are
// painted (MatterGrid_PaintSphere). Returns the cells changed.
int MatterEntity_PaintAt(EntityId id, Vector2d point, float radius_cells, int material, bool surface_only);
// The surface where a contact at the world-frame `point` touches `entity`: the grip and bounce multipliers of the matter
// cell nearest the point (MatterBreak_StruckSubstance), as a 3D body's (MatterBody_SurfaceAt). 1 and 1 for an entity
// that is not matter.
void MatterEntity_SurfaceAt(const Newtonoid2d *entity, Vector2d point, float *out_grip, float *out_bounce);
// Whether the world-frame `point` is on `entity`'s matter: false only for a matter entity whose cell under the point is
// empty (a hole or dent its outline still covers) or outside its cells. True for an entity that is not matter, so
// picking can test the outline first and then this.
bool MatterEntity_HoldsPoint(const Newtonoid2d *entity, Vector2d point);

// The debris store of a world: a 3D world's (World3d.matter, made with the world), or a 2D world's (World2d.matter2d), made
// on first use when `create` (NULL when it does not exist and `create` is false, or memory runs out).
struct MatterDebrisStore *MatterDebris_ForWorld(struct World *world, bool create);

// Knock matter off the 2D matter entity `id` of `world`: the break of world/matter_break.h with the disc of `radius`
// round `centre` (the world's plane), in the entity's frame. The largest group of what is left stays the entity (same
// id; collider, outline, mass and anchor derived again), every other group of at least MATTER_MIN_BODY_CELLS cells and
// every large enough fragment of the removed matter becomes a new matter entity (the parent's look, flags except STATIC
// and PINNED, components that give it its look: extrusion, material), and the rest becomes particles of the world's
// debris. Debris flies away from `centre`, bent towards `outward` (a unit direction in the plane), at `kick`; `severity`
// makes the fragments finer. Seeded as a 3D body's break (its break count and cell count), so the same break comes apart
// the same way. An entity left with no cells is deleted. Entities are added to the world, so a Newtonoid2d pointer held
// by the caller is stale afterwards. Returns the number of cells removed (0: not matter, or the break reached nothing).
int MatterEntity_RemoveInRadius(struct World2d *world, EntityId id, Vector2d centre, float radius, Vector2d outward,
                                float kick, float severity);
// Rebuild every matter entity of `world` whose rebuild waited for the end of the matter system's hit loop (its debris
// store's defer_rebuilds), each once, and empty the list. Entities gone since are skipped.
void MatterEntity_RebuildPending(struct World2d *world);
// Make the debris entities and particles of the breaks of `world` deferred in earlier frames (as
// MatterBody_FinishPending, for 2D matter entities). Called by the matter system at the start of the world's update.
void MatterEntity_FinishPending(struct World2d *world);

#endif // MATTER_ENTITY_H
