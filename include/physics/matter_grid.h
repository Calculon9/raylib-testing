/**********************************************************************************************
*
MATTER GRID MODULE
*
The cells a MATTER body is made of. A matter grid is a box of equal cubic MATTER CELLS (not the world's grid cells), each
empty or holding matter, in the body's own axes. It is the single source of truth for the body: the body's collider
(pieces), mass, centre of mass and inertia are all derived from it (world/matter_body3d.h). The grid keeps its own
geometry: `cell_size` lives only here, and `origin` is the body-axes position of cell (0, 0, 0)'s minimum corner,
measured from the body's centre of mass. Cell (x, y, z) therefore spans origin + (x, y, z) * cell_size up to one cell
more on each axis. A cell's linear index (MatterGrid_Index: x fastest, then y, then z) numbers it for per-cell arrays
such as island labels and for hashing, whatever the storage.
*
MATERIALS. Each cell holds a MATERIAL: 0 is empty, 1 .. MATTER_GRID_MAX_MATERIAL name an entry of the owner's palette
(a matter object's MatterComponent holds up to MATTER_MAX_MATERIALS of them, entities/matter.h). "Solid" means any
material but 0, so the solid/empty calls (IsSolid, Set) work as before; Set fills with material 1.
*
CHUNKED STORAGE. The cells are kept in CHUNKS of 16 x 16 x 16 (MATTER_CHUNK_EDGE). A chunk is EMPTY (no matter, no
memory), UNIFORM (all of its cells inside the grid hold the same material, `material`; no memory) or MIXED (a byte per
cell, the material, 4 KB). Solid and empty regions therefore cost nothing beyond a small chunk record, and whole-grid
passes skip empty chunks and treat uniform ones as a solid block (a uniform chunk is the "full" chunk of those passes).
Edge chunks of a grid whose size is not a multiple of 16 hold fewer cells (`capacity`); their bytes outside the grid
stay 0.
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
// Materials a cell can hold (see MATERIALS): 0 empty, then 1 .. 255. A byte per cell.
#define MATTER_NO_MATERIAL 0
#define MATTER_GRID_MAX_MATERIAL 255
// The chunk size (see CHUNKED STORAGE): 16 cells along each axis, 4096 in all; when MIXED, 4096 bytes, one per cell.
#define MATTER_CHUNK_SHIFT 4
#define MATTER_CHUNK_EDGE (1 << MATTER_CHUNK_SHIFT)
#define MATTER_CHUNK_MASK (MATTER_CHUNK_EDGE - 1)
#define MATTER_CHUNK_CELLS (MATTER_CHUNK_EDGE * MATTER_CHUNK_EDGE * MATTER_CHUNK_EDGE)
// One chunk of cells. EMPTY: count 0. UNIFORM: count == capacity and no cell bytes, every cell `material`. MIXED: cell
// bytes allocated (any count; a full chunk of several materials is MIXED). The bytes are freed as soon as the chunk
// turns EMPTY or UNIFORM.
typedef struct MatterChunk
{
    uint8_t *cells;             // MATTER_CHUNK_CELLS bytes, cell MatterChunk_Place's material, or NULL when EMPTY or UNIFORM
    uint16_t count;             // Cells holding matter
    uint16_t capacity;          // Cells of the chunk inside the grid (MATTER_CHUNK_CELLS except at the far edges)
    uint8_t material;           // UNIFORM: the material of every cell (0 otherwise)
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
    unsigned char material;     // The material of every cell under it (only faces of one material are merged)
} MatterQuad;
// One collision box of a chunk's matter (MatterGrid_ChunkBoxes): the chunk's cells lo .. hi (inclusive, counted from
// the chunk's first cell, so 0 .. MATTER_CHUNK_EDGE - 1), all matter. Bit d of `closed` (the MatterFace direction order:
// +x, -x, +y, -y, +z, -z) is set when every cell just beyond that face is matter too: the face is inside the matter, so
// nothing may be pushed out through it (a body sliding over flat matter does not catch on the seams between boxes).
typedef struct MatterCellBox
{
    uint8_t lo[3], hi[3];
    uint8_t closed;
} MatterCellBox;
// The cached collision boxes of one chunk, rebuilt when a cell of the chunk, or one just across its sides, gains or
// loses matter (a change of material alone keeps them: the boxes only follow where matter is).
typedef struct MatterChunkBoxes
{
    MatterCellBox *boxes;
    int count;
    int capacity;
    bool dirty;                 // Needs rebuilding before use
} MatterChunkBoxes;
// The cached quads of one chunk, rebuilt when the chunk or a neighbouring cell across its sides changes.
typedef struct MatterChunkMesh
{
    MatterQuad *quads;
    int count;
    int capacity;
    bool dirty;                 // Needs remeshing before use
} MatterChunkMesh;
// The hull cache of one chunk (see the hull in matter_grid.c): the linear index of its furthest cell in each of the
// hull's 14 directions (-1 when it holds no matter), worked out again when a cell of it gains or loses matter.
typedef struct MatterChunkHull
{
    int cell[14];
    bool dirty;                 // Needs working out before use
} MatterChunkHull;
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
    MatterChunkBoxes *collision; // One per chunk (the collision box cache), or NULL before the first MatterGrid_ChunkBoxes
    MatterChunkHull *hull_chunks; // One per chunk (the hull cache), or NULL before the first hull is made
    int hull_cells[14][3];      // The cells the last hull was taken from, one per direction (MatterGrid_HullStillHolds)
    bool hull_known;            // hull_cells is set and no cell has gained matter since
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
// The place of cell (x, y, z) within its chunk (x fastest, then y, then z, inside the chunk): 0 .. 4095, the index of its
// byte. A row (y, z) of the chunk is the 16 bytes from place (y, z) with x 0.
static inline int MatterChunk_Place(int x, int y, int z)
{
    return ((z & MATTER_CHUNK_MASK) << (2 * MATTER_CHUNK_SHIFT)) | ((y & MATTER_CHUNK_MASK) << MATTER_CHUNK_SHIFT) |
           (x & MATTER_CHUNK_MASK);
}
// The material of cell (x, y, z), which must be in range: 0 empty, else 1 .. MATTER_GRID_MAX_MATERIAL. An EMPTY or
// UNIFORM chunk answers from its record alone.
static inline int MatterGrid_MaterialAt(const MatterGrid *grid, int x, int y, int z)
{
    const MatterChunk *chunk = MatterGrid_ChunkOf(grid, x, y, z);
    if (!chunk->cells)
    {
        return chunk->material;
    }
    return chunk->cells[MatterChunk_Place(x, y, z)];
}
// Whether cell (x, y, z), which must be in range, holds matter (any material).
static inline bool MatterGrid_CellAt(const MatterGrid *grid, int x, int y, int z)
{
    return MatterGrid_MaterialAt(grid, x, y, z) != MATTER_NO_MATERIAL;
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
// As MatterGrid_Create with max_cells in place of MATTER_MAX_CELLS, for a grid that the whole-grid passes (islands,
// breaking, mass, hull, box fitting) are never run on, such as a 3D world's volume (world/world3d.h), whose cost is its
// chunks rather than its box.
MatterGridId MatterGrid_CreateWithLimit(int dim_x, int dim_y, int dim_z, float cell_size, Vector3d origin,
                                        long long max_cells);
// The grid `id` names, or NULL for MATTER_NO_GRID or an id that is not in use. Valid until the grid is released or the
// next collection (a held id stays valid).
MatterGrid *MatterGrid_Get(MatterGridId id);
// Free the grid `id` now. For a grid the caller made and never handed on, or has just replaced in its component
// (the one owner). Safe on MATTER_NO_GRID or an unused id.
void MatterGrid_Release(MatterGridId id);
// Give cell (x, y, z) material `material` (0 empties it). Updates the count, the revision and the quad cache. False
// outside the grid, for a material over MATTER_GRID_MAX_MATERIAL, or when a chunk turning MIXED cannot get its bytes (the
// cell is then left as it was).
bool MatterGrid_SetMaterial(MatterGrid *grid, int x, int y, int z, int material);
// Give every MATTER cell whose centre lies within `radius` of `centre` (grid frame) material `material` (1 ..
// MATTER_GRID_MAX_MATERIAL); empty cells stay empty (painting changes materials only). Only the box the sphere reaches is
// visited. With `surface_only`, only cells on the surface are painted: those with an empty or outside face neighbour (in a
// one-deep grid, the in-plane neighbours only, since every cell's two flat faces are open), so a stroke lays a skin one
// cell thick. Returns how many cells changed.
int MatterGrid_PaintSphere(MatterGrid *grid, Vector3d centre, float radius, int material, bool surface_only);
// Change every matter cell's material m to map[m] (map[0] is ignored; each map[m] 1 .. MATTER_GRID_MAX_MATERIAL). Returns
// how many cells changed.
int MatterGrid_RemapMaterials(MatterGrid *grid, const int map[MATTER_GRID_MAX_MATERIAL + 1]);
// Make cell (x, y, z) hold matter (`solid` true) or empty. A cell that already holds matter keeps its material; an empty
// one filled gets material 1. Otherwise as MatterGrid_SetMaterial.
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
// a size outside the range, a result over MATTER_MAX_CELLS, a result with no matter, or no memory. A new cell that holds
// matter takes the material covering most of it (MatterGrid_MajorityMaterial).
MatterGridId MatterGrid_Resample(const MatterGrid *grid, float new_size);
// A new grid in cells of `cell_size` (already checked to be in range by the caller) over the box low .. high (the grid's
// origin is `low`), with matter in each cell whose centre `contains(context, centre)` accepts, trimmed to that matter.
// `flat` makes it one layer deep (the box's z extent is ignored; `centre.z` is then low.z plus half a cell). Cells are
// tested in z, y, x order. MATTER_NO_GRID when the lattice would exceed MATTER_MAX_CELLS (logged) or memory runs out.
// The result can hold no matter (the caller checks solid_count). Shared by the 3D and the 2D conversion to matter.
MatterGridId MatterGrid_FromRegion(Vector3d low, Vector3d high, float cell_size, bool flat,
                                   bool (*contains)(void *context, Vector3d centre), void *context);
// The material with the largest `amount` (indexed by material; entry 0, empty, is ignored), ties going to the lower
// number; MATTER_NO_MATERIAL when every amount is 0. Shared by the 3D and 2D resampling.
int MatterGrid_MajorityMaterial(const float amount[MATTER_GRID_MAX_MATERIAL + 1]);
// The material that most of the grid's cells hold (ties going to the lower number); MATTER_NO_MATERIAL when it holds no matter.
// EMPTY and UNIFORM chunks are counted by their records; a MIXED chunk by its cell bytes.
int MatterGrid_DominantMaterial(const MatterGrid *grid);
// One axis-aligned box of matter (MatterGrid_FitBoxes), by its minimum and maximum corners in the grid's frame.
typedef struct MatterBox
{
    Vector3d low, high;
} MatterBox;
// Boxes that make the matter, at most `capacity` of them, written to `out`; returns how many (0: more are needed, an
// empty grid, or no memory). Greedy merging: start at the first cell not yet boxed (x fastest, then y, then z), grow
// along x, then y, then z while every cell taken in is matter. For baking a matter body or entity into fixed pieces
// (MatterGrid_BakePieces, and the 2D bake), shared by 3D and 2D.
int MatterGrid_FitBoxes(const MatterGrid *grid, MatterBox *out, int capacity);
// The grid's one convex piece, in the body's axes (offsets include the origin): the hull of the matter's extreme corners
// in 14 directions (the six axes and the eight diagonals), written to *out_piece. A matter body carries it as its piece
// (it collides by its cells, world3d_collide.c; the hull serves the blocks, shadows and picking). It fills the shape's dents and
// holes. False for an empty grid, corners that span no volume, or no memory.
bool MatterGrid_HullPiece(const MatterGrid *grid, Body3dPiece *out_piece);
// Whether the hull MatterGrid_HullPiece last made from this grid is still exactly its hull: no cell has gained matter
// since, and each of the 14 cells it was taken from (the furthest in each direction) still holds matter. Removing any
// other cell cannot move a furthest cell, so after a break that spared them the body keeps its hull instead of
// scanning every cell again. False when no hull has been made from the grid yet.
bool MatterGrid_HullStillHolds(const MatterGrid *grid);
// The pieces a matter body keeps when it is baked into an ordinary body (MatterBody3d_BakeToPieces): box pieces when at
// most BODY3D_MAX_PIECES boxes make the matter (MatterGrid_FitBoxes on the cells as they are), otherwise the hull
// (MatterGrid_HullPiece). Returns the piece count (1 .. BODY3D_MAX_PIECES), or 0 for an empty grid or no memory.
int MatterGrid_BakePieces(const MatterGrid *grid, Body3dPiece out_pieces[BODY3D_MAX_PIECES]);
// Where the ray origin + t * direction (both in the body's axes, as the grid's `origin`) first enters a cell holding
// matter, for t from 0 up to max_t: walked cell by cell through the grid's box, so holes and dents let it through. A ray
// starting inside matter hits at t = 0. True with *out_t set on a hit.
bool MatterGrid_RayCast(const MatterGrid *grid, Vector3d origin, Vector3d direction, float max_t, float *out_t);
// The grid's exposed faces (those with an empty or outside neighbour), cached: rebuilt only when the revision has
// changed. *out_count receives their number. NULL (and 0) for no faces or no memory. Valid until the grid changes.
const MatterFace *MatterGrid_Faces(MatterGrid *grid, int *out_count);
// Bring the quad cache up to date and return the quad count over all chunks (0 for no matter or no memory). Only the
// chunks marked dirty since the last call are remeshed: MatterGrid_Set marks a cell's chunk and, for a cell on a chunk's
// side, the chunk across that side (its faces there depend on the cell). Each chunk is meshed on its own: per direction
// and per layer, the exposed faces form a mask that is covered greedily by rectangles (grown along u, then v), so a flat
// side of a block is one quad per chunk instead of 256 faces. Only faces of the same material merge, so each quad is
// drawn with one material's look. A damaged chunk of one material is meshed with bit operations on whole 16-cell rows
// (binary greedy meshing: the same quads, many times faster); a chunk of several materials cell by cell.
int MatterGrid_UpdateQuads(MatterGrid *grid);
// The quads of chunk `chunk` (0 .. MatterGrid_ChunkCount - 1) as of the last MatterGrid_UpdateQuads; *out_count gets
// their number. NULL (and 0) when the chunk has none or the cache has not been built.
const MatterQuad *MatterGrid_ChunkQuads(const MatterGrid *grid, int chunk, int *out_count);
// The collision boxes of chunk `chunk` (0 .. MatterGrid_ChunkCount - 1), brought up to date first when the chunk was
// marked dirty (the cache is made on first use, every chunk dirty). The chunk's matter is covered greedily (grown along
// x, then y, then z, inside the chunk), so a full chunk is one box and only ragged chunks need many. A 3D matter body
// collides by these boxes (world3d_collide.c), so holes and dents collide as they are drawn. *out_count gets their number;
// NULL (and 0) for an EMPTY chunk, a chunk out of range or no memory.
const MatterCellBox *MatterGrid_ChunkBoxes(MatterGrid *grid, int chunk, int *out_count);
// The first cell of chunk `chunk` along each axis (its cells start there).
static inline void MatterGrid_ChunkFirstCell(const MatterGrid *grid, int chunk, int out_first[3])
{
    out_first[0] = (chunk % grid->chunks_x) << MATTER_CHUNK_SHIFT;
    out_first[1] = ((chunk / grid->chunks_x) % grid->chunks_y) << MATTER_CHUNK_SHIFT;
    out_first[2] = (chunk / (grid->chunks_x * grid->chunks_y)) << MATTER_CHUNK_SHIFT;
}
// Collection (see SHARED GRID STORE): whether enough grids have been made since the last one for it to be worth
// running; then Begin, Mark every id still held, and End, which frees the grids left unmarked.
bool MatterGrid_WantsCollect(void);
void MatterGrid_BeginCollect(void);
void MatterGrid_Mark(MatterGridId id);
void MatterGrid_EndCollect(void);
// The bytes the grid's cells take (its chunk records plus the bits of its MIXED chunks), for the stats and benchmark.
size_t MatterGrid_StorageBytes(const MatterGrid *grid);
// Free every grid (shutdown). Idempotent.
void MatterGrid_Shutdown(void);
// Start-up self-check, as SunShadow_Verify: island labelling, finer and coarser resampling, the pieces of a box and of
// a ragged shape, the exposed faces. Logs "MATTER GRID: ..." and returns whether every check passed.
bool MatterGrid_Verify(void);
#endif // MATTER_GRID_H
