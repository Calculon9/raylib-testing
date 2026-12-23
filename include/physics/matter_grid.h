/**********************************************************************************************
*
MATTER GRID MODULE
*
The cells a MATTER body is made of. A matter grid is a box of equal cubic MATTER CELLS (not the world's grid cells), each
empty or holding matter, in the body's own axes. It is the single source of truth for the body: the body's collider
(pieces), mass, centre of mass and inertia are all derived from it (world/matter_body.h). The grid keeps its own
geometry: `cell_size` lives only here, and `origin` is the body-axes position of cell (0, 0, 0)'s minimum corner,
measured from the body's centre of mass. Cell (x, y, z) therefore spans origin + (x, y, z) * cell_size up to one cell
more on each axis. Cells are stored x fastest, then y, then z.
*
SHARED GRID STORE. A grid is up to a quarter of a megabyte, so a MatterComponent (a flat POD copied by value) holds a
MatterGridId into a store owned by this module, as a convex piece holds a Body3dConvexId (body3d.h). Unlike a convex
solid, a grid is mutable and owned by exactly one component. Grids no longer held by any component are freed by a
collection at a safe point of the frame, as the convex solids are: Begin, Mark every id still held (the registry walks
its matter components: EntityRegistry_MarkMatterGrids), End. A grid made and not (yet) held is freed by
MatterGrid_Release or the next collection.
*
**********************************************************************************************/
#ifndef MATTER_GRID_H
#define MATTER_GRID_H
#include <stdbool.h>
#include <stdint.h>
#include "physics/body3d.h"  // Body3dPiece, BODY3D_MAX_PIECES
#include "math/cvectors3d.h" // Vector3d
// Most matter cells in one grid (its full box, empty cells included), and the range of cell sizes (world units).
#define MATTER_MAX_CELLS 262144
#define MATTER_MIN_CELL_SIZE 0.01f
#define MATTER_MAX_CELL_SIZE 10.0f
#define MATTER_DEFAULT_CELL_SIZE 0.1f
// A grid's handle: its slot in the store plus one, so 0 is "none" (a zeroed component holds no grid).
typedef uint32_t MatterGridId;
#define MATTER_NO_GRID ((MatterGridId)0)
// The six face directions of a cell, in the order of MatterFace.direction: +x, -x, +y, -y, +z, -z.
#define MATTER_FACE_DIRECTIONS 6
// One exposed face of a matter cell (its neighbour in `direction` is empty or outside the grid), for drawing.
typedef struct MatterFace
{
    int x, y, z;                // The cell it belongs to
    unsigned char direction;    // 0 .. MATTER_FACE_DIRECTIONS - 1 (see above)
} MatterFace;
typedef struct MatterGrid
{
    float cell_size;            // Edge of one cell, MATTER_MIN_CELL_SIZE .. MATTER_MAX_CELL_SIZE
    Vector3d origin;            // Body axes, from the centre of mass: the minimum corner of cell (0, 0, 0)
    int dim_x, dim_y, dim_z;    // Cells along each axis, each >= 1, product <= MATTER_MAX_CELLS
    unsigned char *cells;       // dim_x * dim_y * dim_z bytes: 0 empty, 1 matter
    int solid_count;            // Cells holding matter
    unsigned int revision;      // Counts every change of the cells (the face cache is rebuilt when it moves on)
    MatterFace *faces;          // The cached exposed faces (MatterGrid_Faces), or NULL before the first call
    int face_count;
    int face_capacity;
    unsigned int faces_revision; // The revision `faces` was built for
    bool marked;                // Private: the current collection's mark
} MatterGrid;
// The number of cells in the grid's box (empty ones included).
static inline int MatterGrid_CellCount(const MatterGrid *grid)
{
    return grid->dim_x * grid->dim_y * grid->dim_z;
}
// The linear index of cell (x, y, z) (x fastest, then y, then z). The cell must be in range.
static inline int MatterGrid_Index(const MatterGrid *grid, int x, int y, int z)
{
    return (z * grid->dim_y + y) * grid->dim_x + x;
}
// A new grid of dim_x * dim_y * dim_z empty cells of size `cell_size` with `origin` as above. MATTER_NO_GRID for a size
// outside the range, a dimension below 1, more than MATTER_MAX_CELLS cells, a non-finite origin or no memory.
MatterGridId MatterGrid_Create(int dim_x, int dim_y, int dim_z, float cell_size, Vector3d origin);
// The grid `id` names, or NULL for MATTER_NO_GRID or an id that is not in use. Valid until the grid is released or the
// next collection (a held id stays valid).
MatterGrid *MatterGrid_Get(MatterGridId id);
// Free the grid `id` now. For a grid the caller made and never handed on, or has just replaced in its component
// (the one owner). Safe on MATTER_NO_GRID or an unused id.
void MatterGrid_Release(MatterGridId id);
// Whether cell (x, y, z) holds matter (false outside the grid).
bool MatterGrid_IsSolid(const MatterGrid *grid, int x, int y, int z);
// Make cell (x, y, z) hold matter (`solid` true) or empty. Updates the count and the revision. False outside the grid.
bool MatterGrid_Set(MatterGrid *grid, int x, int y, int z, bool solid);
// Shrink the grid to the smallest box holding all its matter (origin moved to match). True when it holds matter (a
// grid that could not be shrunk for lack of memory is left as it was and still counts); false for an empty grid, which
// is left as it was.
bool MatterGrid_Trim(MatterGrid *grid);
// Label the 6-connected groups of matter cells (cells sharing a face): labels[MatterGrid_Index] is the group number
// 1 .. n for a matter cell and 0 for an empty one. `labels` holds MatterGrid_CellCount(grid) ints. Returns n, or -1
// when memory runs out.
int MatterGrid_LabelIslands(const MatterGrid *grid, int *labels);
// A new grid holding only the cells labelled `label` (labels from MatterGrid_LabelIslands), in the tightest box, same
// cell size, origin placed so every cell keeps its body-axes position. MATTER_NO_GRID when no cell has that label.
MatterGridId MatterGrid_Extract(const MatterGrid *grid, const int *labels, int label);
// A new grid of the same matter in cells of `new_size`, centred over the old grid's extent (the new grid's whole cells
// overshoot the old extent by less than a cell; the overshoot is split evenly between both sides of each axis, so
// coarsening is symmetric and the matter stays where it was) and trimmed. Each new cell takes the
// fraction of its volume that old matter covers and holds matter when that is at least half. Finer by a whole ratio
// keeps the shape exactly (each cell splits into k^3); coarser loses detail by the half-volume rule. MATTER_NO_GRID for
// a size outside the range, a result over MATTER_MAX_CELLS, a result with no matter, or no memory.
MatterGridId MatterGrid_Resample(const MatterGrid *grid, float new_size);
// The collider of the grid, as pieces in the body's axes (offsets include the origin): greedy-merged boxes when at most
// BODY3D_MAX_PIECES make the matter (scanning x, then y, then z, growing a box along x, then y, then z while every cell
// is matter), otherwise ONE convex piece, the hull of the matter's extreme corners in 14 directions (the six axes and
// the eight diagonals). Returns the piece count (1 .. BODY3D_MAX_PIECES), or 0 for an empty grid or no memory. The
// convex piece is an approximation (it fills the shape's dents); out_is_hull, when not NULL, says which was made.
int MatterGrid_BuildPieces(const MatterGrid *grid, Body3dPiece out_pieces[BODY3D_MAX_PIECES], bool *out_is_hull);
// The grid's exposed faces (those with an empty or outside neighbour), cached: rebuilt only when the revision has
// changed. *out_count receives their number. NULL (and 0) for no faces or no memory. Valid until the grid changes.
const MatterFace *MatterGrid_Faces(MatterGrid *grid, int *out_count);
// Collection (see SHARED GRID STORE): whether enough grids have been made since the last one for it to be worth
// running; then Begin, Mark every id still held, and End, which frees the grids left unmarked.
bool MatterGrid_WantsCollect(void);
void MatterGrid_BeginCollect(void);
void MatterGrid_Mark(MatterGridId id);
void MatterGrid_EndCollect(void);
// How many grids the store holds (for the stats and tests).
int MatterGrid_Count(void);
// Free every grid (shutdown). Idempotent.
void MatterGrid_Shutdown(void);
// Start-up self-check, as SunShadow_Verify: island labelling, finer and coarser resampling, the pieces of a box and of
// a ragged shape, the exposed faces. Logs "MATTER GRID: ..." and returns whether every check passed.
bool MatterGrid_Verify(void);
#endif // MATTER_GRID_H
