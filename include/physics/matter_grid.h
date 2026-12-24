/**********************************************************************************************
*
MATTER GRID MODULE
*
The cells a MATTER body is made of. A matter grid is a box of equal cubic MATTER CELLS (not the world's grid cells), each
empty or holding matter, in the body's own axes. It is the single source of truth for the body: the body's collider
(pieces), mass, centre of mass and inertia are all derived from it (world/matter_body.h). The grid keeps its own
geometry: `cell_size` lives only here, and `origin` is the body-axes position of cell (0, 0, 0)'s minimum corner,
measured from the body's centre of mass. Cell (x, y, z) therefore spans origin + (x, y, z) * cell_size up to one cell
more on each axis. A cell's linear index (MatterGrid_Index: x fastest, then y, then z) numbers it for per-cell arrays
such as island labels and for hashing, whatever the storage.
*
CHUNKED STORAGE. The cells are kept in CHUNKS of 16 x 16 x 16 (MATTER_CHUNK_EDGE). A chunk is EMPTY (no matter, no
memory), FULL (all of its cells inside the grid hold matter, no memory) or MIXED (one bit per cell, 512 bytes). Solid
and empty regions therefore cost nothing beyond a small chunk record, and whole-grid passes skip empty chunks and treat
full ones as a block. Edge chunks of a grid whose size is not a multiple of 16 hold fewer cells (`capacity`); their bits
outside the grid stay 0.
*
SHARED GRID STORE. A grid can hold millions of cells, so a MatterComponent (a flat POD copied by value) holds a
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
#include <stddef.h>          // size_t
#include <stdint.h>
#include "physics/body3d.h"  // Body3dPiece, BODY3D_MAX_PIECES
#include "math/cvectors3d.h" // Vector3d
// Most matter cells in one grid (its full box, empty cells included; 128^3, two megabytes of cells), and the range of
// cell sizes (world units). A break works over a box around its hit (world/matter_break.h), so its cost follows the hit's
// size rather than this; whole-grid passes (faces, collider pieces, mass) still scale with the grid.
#define MATTER_MAX_CELLS 2097152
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
// The chunk size (see CHUNKED STORAGE): 16 cells along each axis, 4096 in all, 64 words of 64 bits when MIXED.
#define MATTER_CHUNK_SHIFT 4
#define MATTER_CHUNK_EDGE (1 << MATTER_CHUNK_SHIFT)
#define MATTER_CHUNK_MASK (MATTER_CHUNK_EDGE - 1)
#define MATTER_CHUNK_CELLS (MATTER_CHUNK_EDGE * MATTER_CHUNK_EDGE * MATTER_CHUNK_EDGE)
#define MATTER_CHUNK_WORDS (MATTER_CHUNK_CELLS / 64)
// One chunk of cells. EMPTY: count 0. FULL: count == capacity. MIXED: anything between, with `bits` allocated. Only a
// MIXED chunk has bits; they are freed as soon as it turns EMPTY or FULL.
typedef struct MatterChunk
{
    uint64_t *bits;             // MATTER_CHUNK_WORDS words (bit MatterChunk_Bit), or NULL when EMPTY or FULL
    uint16_t count;             // Cells holding matter
    uint16_t capacity;          // Cells of the chunk inside the grid (MATTER_CHUNK_CELLS except at the far edges)
} MatterChunk;
// One drawing quad: a rectangle of exposed cell faces merged by greedy meshing (see MatterGrid_ChunkQuads). Its faces
// all look along `direction` (as MatterFace); (x, y, z) is its first cell (lowest on every axis), and it spans `size_u`
// cells along the direction's first in-plane axis ((axis + 1) % 3) and `size_v` along the second ((axis + 2) % 3).
// A quad never crosses a chunk, so a change only remeshes the chunks it touches.
typedef struct MatterQuad
{
    int x, y, z;
    unsigned char direction;    // 0 .. MATTER_FACE_DIRECTIONS - 1
    unsigned char size_u, size_v; // 1 .. MATTER_CHUNK_EDGE
} MatterQuad;
// The cached quads of one chunk, rebuilt when the chunk or a neighbouring cell across its sides changes.
typedef struct MatterChunkMesh
{
    MatterQuad *quads;
    int count;
    int capacity;
    bool dirty;                 // Needs remeshing before use
} MatterChunkMesh;
typedef struct MatterGrid
{
    float cell_size;            // Edge of one cell, MATTER_MIN_CELL_SIZE .. MATTER_MAX_CELL_SIZE
    Vector3d origin;            // Body axes, from the centre of mass: the minimum corner of cell (0, 0, 0)
    int dim_x, dim_y, dim_z;    // Cells along each axis, each >= 1, product <= MATTER_MAX_CELLS
    MatterChunk *chunks;        // chunks_x * chunks_y * chunks_z chunks, x fastest, then y, then z
    int chunks_x, chunks_y, chunks_z; // Chunks along each axis (the dimensions divided by 16, rounded up)
    int solid_count;            // Cells holding matter
    unsigned int revision;      // Counts every change of the cells (the face cache is rebuilt when it moves on)
    MatterFace *faces;          // The cached exposed faces (MatterGrid_Faces), or NULL before the first call
    int face_count;
    int face_capacity;
    unsigned int faces_revision; // The revision `faces` was built for
    MatterChunkMesh *meshes;    // One per chunk (the quad cache), or NULL before the first MatterGrid_UpdateQuads
    int quad_count;             // Quads over all chunks, as of the last MatterGrid_UpdateQuads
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
// The number of chunks in the grid.
static inline int MatterGrid_ChunkCount(const MatterGrid *grid)
{
    return grid->chunks_x * grid->chunks_y * grid->chunks_z;
}
// The chunk holding cell (x, y, z), which must be in range.
static inline const MatterChunk *MatterGrid_ChunkOf(const MatterGrid *grid, int x, int y, int z)
{
    return &grid->chunks[(((z >> MATTER_CHUNK_SHIFT) * grid->chunks_y) + (y >> MATTER_CHUNK_SHIFT)) * grid->chunks_x +
                         (x >> MATTER_CHUNK_SHIFT)];
}
// The bit of cell (x, y, z) within its chunk's bits (x fastest, then y, then z, inside the chunk).
static inline int MatterChunk_Bit(int x, int y, int z)
{
    return ((z & MATTER_CHUNK_MASK) << (2 * MATTER_CHUNK_SHIFT)) | ((y & MATTER_CHUNK_MASK) << MATTER_CHUNK_SHIFT) |
           (x & MATTER_CHUNK_MASK);
}
// Whether cell (x, y, z), which must be in range, holds matter. An EMPTY or FULL chunk answers from its count alone.
static inline bool MatterGrid_CellAt(const MatterGrid *grid, int x, int y, int z)
{
    const MatterChunk *chunk = MatterGrid_ChunkOf(grid, x, y, z);
    if (!chunk->bits)
    {
        return chunk->count != 0;
    }
    const int bit = MatterChunk_Bit(x, y, z);
    return ((chunk->bits[bit >> 6] >> (bit & 63)) & 1u) != 0;
}
// Whether cell (x, y, z) holds matter (false outside the grid).
static inline bool MatterGrid_IsSolid(const MatterGrid *grid, int x, int y, int z)
{
    if (x < 0 || y < 0 || z < 0 || x >= grid->dim_x || y >= grid->dim_y || z >= grid->dim_z)
    {
        return false;
    }
    return MatterGrid_CellAt(grid, x, y, z);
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
// Make cell (x, y, z) hold matter (`solid` true) or empty. Updates the count and the revision. False outside the grid,
// or when a chunk turning MIXED cannot get its bits (the cell is then left as it was).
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
// Bring the quad cache up to date and return the quad count over all chunks (0 for no matter or no memory). Only the
// chunks marked dirty since the last call are remeshed: MatterGrid_Set marks a cell's chunk and, for a cell on a chunk's
// side, the chunk across that side (its faces there depend on the cell). Each chunk is meshed on its own: per direction
// and per layer, the exposed faces form a mask that is covered greedily by rectangles (grown along u, then v), so a flat
// side of a block is one quad per chunk instead of 256 faces.
int MatterGrid_UpdateQuads(MatterGrid *grid);
// The quads of chunk `chunk` (0 .. MatterGrid_ChunkCount - 1) as of the last MatterGrid_UpdateQuads; *out_count gets
// their number. NULL (and 0) when the chunk has none or the cache has not been built.
const MatterQuad *MatterGrid_ChunkQuads(const MatterGrid *grid, int chunk, int *out_count);
// Collection (see SHARED GRID STORE): whether enough grids have been made since the last one for it to be worth
// running; then Begin, Mark every id still held, and End, which frees the grids left unmarked.
bool MatterGrid_WantsCollect(void);
void MatterGrid_BeginCollect(void);
void MatterGrid_Mark(MatterGridId id);
void MatterGrid_EndCollect(void);
// How many grids the store holds (for the stats and tests).
int MatterGrid_Count(void);
// The bytes the grid's cells take (its chunk records plus the bits of its MIXED chunks), for the stats and benchmark.
size_t MatterGrid_StorageBytes(const MatterGrid *grid);
// Free every grid (shutdown). Idempotent.
void MatterGrid_Shutdown(void);
// Start-up self-check, as SunShadow_Verify: island labelling, finer and coarser resampling, the pieces of a box and of
// a ragged shape, the exposed faces. Logs "MATTER GRID: ..." and returns whether every check passed.
bool MatterGrid_Verify(void);
#endif // MATTER_GRID_H
