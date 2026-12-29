/**********************************************************************************************
*
MATTER BREAK MODULE
*
How a break takes matter off a grid of cells, shared by 3D matter bodies (world/matter_body3d.h) and 2D matter entities
(world/matter_body2d.h). It works on the cells alone, in the grid's own frame; what the pieces become in a world (new
bodies or entities, particles) is left to the caller's SINK, so both kinds of object break by exactly the same rules:
*
1. The HIT: every matter cell whose centre lies within the radius of the break's centre goes, its edge roughened
   deterministically from the cell's index by the brittleness of that cell's own substance (a brittle edge is ragged;
   a scene replays the same).
2. COHESION: cells the hit leaves hanging loose go too, each judged by its own substance's cohesion (one pass, no
   cascade; see MarkLooseCells).
3. The SURVIVORS are split into their face-connected islands: the largest stays in the grid (the parent), each other
   island of at least MATTER_MIN_BODY_CELLS cells is handed to the sink as a new object (no push), a smaller one flies
   off as particles.
4. The REMOVED matter is cut into FRAGMENTS (world/matter_body3d.h: Fragmentation; `severity` makes them finer), laid out
   from `seed`: a fragment of fewer than MATTER_MIN_BODY_CELLS cells flies off as particles, a larger one is handed to
   the sink as a debris object (pushed by `kick`) while `max_debris` allows, else particles. Fragments are only cut until
   the debris objects and a world's MATTER_MAX_PARTICLES particles are spent; the rest of the removed matter is DUST,
   removed without being cut or shown, so a large blast costs little more than a small one past that point.
*
A one-cell-deep grid (a 2D body's) breaks the same way when the break's centre is at the cells' height: distances are
then measured across the plane only.
*
**********************************************************************************************/
#ifndef MATTER_BREAK_H
#define MATTER_BREAK_H

#include <stdbool.h>
#include "entities/entity_id.h"
#include "entities/matter.h"     // MatterPalette
#include "entities/substance.h"  // Substance
#include "physics/matter_grid.h" // MatterGrid, MatterGridId

// The smallest number of cells that make an object of their own; fewer fly off as particles.
#define MATTER_MIN_BODY_CELLS 4

// How a break's removed matter is cut into fragments (MatterBreak_Fragment): the struck substance, the break's centre
// (in the removed matter's frame, which is the parent's) and radius, its severity and seed, the debris push `kick` and
// the most debris objects to make.
typedef struct MatterFragmentJob
{
    Substance substance;
    Vector3d centre;
    float radius;
    float severity;
    float kick;
    unsigned int seed;
    int max_debris;
} MatterFragmentJob;

// What a break's pieces become, supplied by the object kind that is breaking.
typedef struct MatterBreakSink
{
    void *context;
    // Make a new matter object of the cells of grid `cells` (in the breaking object's frame), which it takes over on
    // success. `kick` is the speed a debris piece flies away from the break with (0 for an island of the survivors).
    // Returns the new id, or INVALID_ENTITY_ID (the grid is still the break's, which frees it) on failure.
    EntityId (*spawn)(void *context, MatterGridId cells, float kick);
    // Cell (x, y, z) of `grid` flies off as a particle at `kick`.
    void (*particle)(void *context, const MatterGrid *grid, int x, int y, int z, float kick);
    // Optional (NULL: the removed matter is cut up at once). Take over the break's removed matter, grid `taken`, to cut
    // it up later with `job` (MatterBreak_Fragment, through a sink like this one): its debris and particles are only
    // looks, so they need not cost the frame of the break. True when taken over (the grid is then the sink's to pass on
    // or release); false to have it cut up now.
    bool (*defer)(void *context, MatterGridId taken, const MatterFragmentJob *job);
    // True when the breaking grid is fixed terrain (a 3D world's volume): what is left of it stays as it is, so groups
    // the break cuts off are not split away (and the whole-grid island passes never run on it). False for a body.
    bool anchored;
} MatterBreakSink;

// A number in [0, 1) that depends only on `index` and `salt` (an integer hash): the randomness of a break, without a
// random generator, so replaying a scene gives the same break.
float MatterBreak_CellHash(int index, unsigned int salt);

// The centre of cell (x, y, z), and the mean of the centres of the grid's matter cells (its middle when it has none), in
// the grid's frame.
Vector3d MatterBreak_CellCentre(const MatterGrid *grid, int x, int y, int z);
Vector3d MatterBreak_GridCentroid(const MatterGrid *grid);
// The direction debris at `point` flies in: away from the break's `centre`, bent towards `outward` (all in one frame;
// the sum of the two unit directions, made unit). `outward` alone when the point is at the centre. A 2D body's break
// passes z = 0 for all three.
Vector3d MatterBreak_AwayFrom(Vector3d point, Vector3d centre, Vector3d outward);

// The substance of the matter a hit at `point` (grid frame) strikes: the material of the matter cell whose centre is
// nearest it, searched within two cells; material 1 when none is that close. Decides a hit's removal radius (hardness,
// brittleness) and the fragments' sizes and variation.
const Substance *MatterBreak_StruckSubstance(const MatterGrid *grid, const MatterPalette *palette, Vector3d point);
// ---- Steps both kinds' matter edits share (matter_body2d.c and matter_body3d.c call them in the same order) ------------
// The cells of the matter object `id` that a break left it, to be trimmed and rebuilt from; NULL when it is gone since
// (no matter component, or broken to nothing).
MatterGrid *MatterBreak_GridToSettle(EntityId id);
// Take the matter off object `id` once it is baked to pieces: remove its component and release its grid (the grid had
// one owner). Does nothing when `id` holds no matter.
void MatterBreak_DropMatter(EntityId id);
// First step of a cell-size change: `replacement` (a freshly resampled grid) becomes the component's grid. Returns the
// grid it replaced, which the caller passes to MatterBreak_FinishSwap once the object has been rebuilt from it.
MatterGridId MatterBreak_SwapGrid(MatterComponent *matter, MatterGridId replacement);
// Last step: when `rebuilt` the previous grid is released and true returned; otherwise the previous grid is put back,
// the replacement released and false returned (the object keeps its old cells).
bool MatterBreak_FinishSwap(MatterComponent *matter, MatterGridId previous, MatterGridId replacement, bool rebuilt);

// Apply a break to `grid` (see the module comment): centre `centre` and `radius` in the grid's frame, by the materials'
// substances in `palette`, `severity` (>= 0) and `seed`. `radius` is the reach in the struck substance
// (MatterBreak_StruckSubstance at `centre`), which also sizes the fragments; a material of hardness h reaches
// (h_struck / h)^(1/3) times as far (^(1/2) in a one-deep grid), so a hard core holds out inside a soft shell. Each
// cell's own substance decides its jagged edge (brittleness) and whether it hangs loose (cohesion). Debris objects are pushed at `kick`; at most `max_debris` of them are made, and their ids are
// written to `debris_ids` (`*debris_count` of them). Afterwards the grid holds only the parent's cells (not trimmed; it
// may hold none, when the break took everything). Returns the number of cells removed (0: the break reached nothing, or
// memory ran out before anything changed).
int MatterBreak_Apply(MatterGrid *grid, const MatterPalette *palette, Vector3d centre, float radius, float severity,
                      unsigned int seed, float kick, int max_debris, const MatterBreakSink *sink, EntityId *debris_ids,
                      int *debris_count);

// Cut a break's removed matter, grid `taken` (released here), into fragments by `job` and hand them to `sink` (whose
// `defer` is not used): debris objects (their ids written to `debris_ids`, `*debris_count` of them, at most
// job->max_debris) and particles; the rest is dust. MatterBreak_Apply does this at once unless its sink defers it.
void MatterBreak_Fragment(MatterGridId taken, const MatterFragmentJob *job, const MatterBreakSink *sink,
                          EntityId *debris_ids, int *debris_count);

#endif // MATTER_BREAK_H
