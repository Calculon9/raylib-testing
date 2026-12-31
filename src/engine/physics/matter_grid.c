/**********************************************************************************************
*
MATTER GRID MODULE (implementation)
*
**********************************************************************************************/
#include "physics/matter_grid.h"
#include <limits.h> // INT_MAX (the hull's tie-break)
#include <math.h>
#include "common/log.h"
#include "memory/cmemory.h" // TryAllocateBytes / Deallocate / MemorySet / MemoryCopy

// Tolerance when a length divided by a cell size is rounded up to whole cells (0.8 / 0.1 is 8.0000001, not 9 cells).
#define MATTER_CEIL_TOLERANCE 1e-3f
// A new cell holds matter when old matter covers at least half of it (less this, so an exact half survives rounding).
#define MATTER_HALF_VOLUME (0.5f - 1e-4f)

//----------------------------------------------------------------------------------
// The store: a growing array of grids, a grid's id being its slot plus one
//----------------------------------------------------------------------------------
static MatterGrid **s_grids = NULL;   // Slot -> grid, NULL when free
static int s_slots = 0;               // Slots in use (free ones included): ids are at most this
static int s_capacity = 0;            // Slots allocated
static int s_live = 0;                // Grids held
static int s_live_after_collect = 0;  // Grids held when the last collection ended

// The bytes of one MIXED chunk's cells (one per cell).
#define CHUNK_CELL_BYTES ((size_t)MATTER_CHUNK_CELLS)

// Whether a chunk row (16 cell bytes, MatterChunk_Place) holds no matter: read as two 64-bit words (memcpy, so the
// bytes need no alignment), both zero.
static inline bool RowIsEmpty(const uint8_t *row)
{
    uint64_t words[2];
    memcpy(words, row, sizeof words);
    return (words[0] | words[1]) == 0;
}

// Free a chunk array of `count` chunks and the bits of its MIXED chunks; *chunks is set to NULL.
static void FreeChunks(MatterChunk **chunks, int count)
{
    for (int c = 0; c < count; c++)
    {
        if ((*chunks)[c].cells)
        {
            Deallocate((void **)&(*chunks)[c].cells, CHUNK_CELL_BYTES);
        }
    }
    Deallocate((void **)chunks, (size_t)count * sizeof(MatterChunk));
}

// Free the grid's quad cache (every chunk's quads and the per-chunk records); it is rebuilt by the next
// MatterGrid_UpdateQuads.
static void FreeMeshes(MatterGrid *grid)
{
    if (!grid->meshes)
    {
        return;
    }
    const int chunk_count = MatterGrid_ChunkCount(grid);
    for (int c = 0; c < chunk_count; c++)
    {
        if (grid->meshes[c].quads)
        {
            Deallocate((void **)&grid->meshes[c].quads, (size_t)grid->meshes[c].capacity * sizeof(MatterQuad));
        }
    }
    Deallocate((void **)&grid->meshes, (size_t)chunk_count * sizeof(MatterChunkMesh));
    grid->quad_count = 0;
}

// Free the grid's collision box cache (every chunk's boxes and the per-chunk records); it is rebuilt by the next
// MatterGrid_ChunkBoxes.
static void FreeCollision(MatterGrid *grid)
{
    if (!grid->collision)
    {
        return;
    }
    const int chunk_count = MatterGrid_ChunkCount(grid);
    for (int c = 0; c < chunk_count; c++)
    {
        if (grid->collision[c].boxes)
        {
            Deallocate((void **)&grid->collision[c].boxes, (size_t)grid->collision[c].capacity * sizeof(MatterCellBox));
        }
    }
    Deallocate((void **)&grid->collision, (size_t)chunk_count * sizeof(MatterChunkBoxes));
}

// Free the grid's hull cache; it is rebuilt by the next hull.
static void FreeHullCache(MatterGrid *grid)
{
    if (grid->hull_chunks)
    {
        Deallocate((void **)&grid->hull_chunks, (size_t)MatterGrid_ChunkCount(grid) * sizeof(MatterChunkHull));
    }
}
// Free a grid's memory (its cells, its face, quad, collision and hull caches and itself); *grid is set to NULL.
static void FreeGrid(MatterGrid **grid)
{
    MatterGrid *g = *grid;
    FreeMeshes(g);
    FreeCollision(g);
    FreeHullCache(g);
    if (g->chunks)
    {
        FreeChunks(&g->chunks, MatterGrid_ChunkCount(g));
    }
    if (g->faces)
    {
        Deallocate((void **)&g->faces, (size_t)g->face_capacity * sizeof(MatterFace));
    }
    Deallocate((void **)grid, sizeof(MatterGrid));
}

// Grow the slot array to at least `wanted` slots. False when memory runs out (nothing changed).
static bool GrowSlots(int wanted)
{
    if (wanted <= s_capacity)
    {
        return true;
    }
    int capacity = (s_capacity > 0) ? s_capacity : 16;
    while (capacity < wanted)
    {
        capacity *= 2;
    }
    MatterGrid **grids = (MatterGrid **)TryAllocateBytes((size_t)capacity * sizeof(MatterGrid *));
    if (!grids)
    {
        return false;
    }
    for (int slot = 0; slot < s_slots; slot++)
    {
        grids[slot] = s_grids[slot];
    }
    if (s_grids)
    {
        Deallocate((void **)&s_grids, (size_t)s_capacity * sizeof(MatterGrid *));
    }
    s_grids = grids;
    s_capacity = capacity;
    return true;
}

// Whether every component of v is finite.
static bool OriginIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

// Whether `size` is a usable cell size.
static bool CellSizeIsValid(float size)
{
    return isfinite(size) && size >= MATTER_MIN_CELL_SIZE && size <= MATTER_MAX_CELL_SIZE;
}

MatterGridId MatterGrid_Create(int dim_x, int dim_y, int dim_z, float cell_size, Vector3d origin)
{
    return MatterGrid_CreateWithLimit(dim_x, dim_y, dim_z, cell_size, origin, MATTER_MAX_CELLS);
}
MatterGridId MatterGrid_CreateWithLimit(int dim_x, int dim_y, int dim_z, float cell_size, Vector3d origin,
                                        long long max_cells)
{
    // The product is taken in 64 bits so a huge box is refused rather than wrapping round.
    if (!CellSizeIsValid(cell_size) || dim_x < 1 || dim_y < 1 || dim_z < 1 || !OriginIsFinite(origin) ||
        (long long)dim_x * dim_y * dim_z > max_cells)
    {
        return MATTER_NO_GRID;
    }
    // A free slot (or a new one at the end).
    int slot = 0;
    while (slot < s_slots && s_grids[slot])
    {
        slot++;
    }
    if (slot == s_slots && !GrowSlots(s_slots + 1))
    {
        return MATTER_NO_GRID;
    }
    MatterGrid *grid = (MatterGrid *)TryAllocateBytes(sizeof(MatterGrid)); // Zeroed: empty, no faces, revision 0
    if (!grid)
    {
        return MATTER_NO_GRID;
    }
    // Every chunk starts EMPTY (zeroed: no bits, count 0); only its capacity, the cells it has inside the grid, is set.
    grid->chunks_x = (dim_x + MATTER_CHUNK_MASK) >> MATTER_CHUNK_SHIFT;
    grid->chunks_y = (dim_y + MATTER_CHUNK_MASK) >> MATTER_CHUNK_SHIFT;
    grid->chunks_z = (dim_z + MATTER_CHUNK_MASK) >> MATTER_CHUNK_SHIFT;
    grid->chunks = (MatterChunk *)TryAllocateBytes((size_t)MatterGrid_ChunkCount(grid) * sizeof(MatterChunk));
    if (!grid->chunks)
    {
        Deallocate((void **)&grid, sizeof(MatterGrid));
        return MATTER_NO_GRID;
    }
    for (int cz = 0; cz < grid->chunks_z; cz++)
    {
        const int ez = (dim_z - (cz << MATTER_CHUNK_SHIFT) < MATTER_CHUNK_EDGE) ? dim_z - (cz << MATTER_CHUNK_SHIFT) : MATTER_CHUNK_EDGE;
        for (int cy = 0; cy < grid->chunks_y; cy++)
        {
            const int ey = (dim_y - (cy << MATTER_CHUNK_SHIFT) < MATTER_CHUNK_EDGE) ? dim_y - (cy << MATTER_CHUNK_SHIFT) : MATTER_CHUNK_EDGE;
            for (int cx = 0; cx < grid->chunks_x; cx++)
            {
                const int ex = (dim_x - (cx << MATTER_CHUNK_SHIFT) < MATTER_CHUNK_EDGE) ? dim_x - (cx << MATTER_CHUNK_SHIFT) : MATTER_CHUNK_EDGE;
                grid->chunks[((cz * grid->chunks_y) + cy) * grid->chunks_x + cx].capacity = (uint16_t)(ex * ey * ez);
            }
        }
    }
    grid->cell_size = cell_size;
    grid->origin = origin;
    grid->dim_x = dim_x;
    grid->dim_y = dim_y;
    grid->dim_z = dim_z;
    s_grids[slot] = grid;
    if (slot == s_slots)
    {
        s_slots++;
    }
    s_live++;
    return (MatterGridId)(slot + 1);
}

MatterGrid *MatterGrid_Get(MatterGridId id)
{
    if (id == MATTER_NO_GRID || (int)id > s_slots)
    {
        return NULL;
    }
    return s_grids[id - 1];
}

void MatterGrid_Release(MatterGridId id)
{
    if (!MatterGrid_Get(id))
    {
        return;
    }
    FreeGrid(&s_grids[id - 1]); // Sets the slot to NULL (free)
    s_live--;
    // Trailing free slots are given back, so ids stay low.
    while (s_slots > 0 && !s_grids[s_slots - 1])
    {
        s_slots--;
    }
}

// The cells of chunk (cx, cy, cz) inside the grid: lo .. hi - 1 on each axis (hi exclusive).
static void ChunkCells(const MatterGrid *grid, int cx, int cy, int cz, int lo[3], int hi[3])
{
    const int chunk[3] = {cx, cy, cz};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    for (int a = 0; a < 3; a++)
    {
        lo[a] = chunk[a] << MATTER_CHUNK_SHIFT;
        hi[a] = (lo[a] + MATTER_CHUNK_EDGE < dims[a]) ? lo[a] + MATTER_CHUNK_EDGE : dims[a];
    }
}

// Give an EMPTY or UNIFORM chunk (cx, cy, cz) its cell bytes, matching what it holds (every in-grid cell its `material`;
// all zero when EMPTY), so it can become MIXED. False when memory runs out.
static bool GiveChunkCells(const MatterGrid *grid, MatterChunk *chunk, int cx, int cy, int cz)
{
    chunk->cells = (uint8_t *)TryAllocateBytes(CHUNK_CELL_BYTES); // Zeroed: the EMPTY pattern
    if (!chunk->cells)
    {
        return false;
    }
    if (chunk->count == 0)
    {
        return true;
    }
    int lo[3], hi[3];
    ChunkCells(grid, cx, cy, cz, lo, hi);
    for (int z = lo[2]; z < hi[2]; z++)
    {
        for (int y = lo[1]; y < hi[1]; y++)
        {
            for (int x = lo[0]; x < hi[0]; x++)
            {
                chunk->cells[MatterChunk_Place(x, y, z)] = chunk->material;
            }
        }
    }
    chunk->material = MATTER_NO_MATERIAL; // Only a UNIFORM chunk keeps it in the record
    return true;
}

// Whether every in-grid cell of MIXED chunk (cx, cy, cz) holds `material` (so the chunk can become UNIFORM).
static bool ChunkAllMaterial(const MatterGrid *grid, const MatterChunk *chunk, int cx, int cy, int cz, int material)
{
    int lo[3], hi[3];
    ChunkCells(grid, cx, cy, cz, lo, hi);
    for (int z = lo[2]; z < hi[2]; z++)
    {
        for (int y = lo[1]; y < hi[1]; y++)
        {
            for (int x = lo[0]; x < hi[0]; x++)
            {
                if (chunk->cells[MatterChunk_Place(x, y, z)] != material)
                {
                    return false;
                }
            }
        }
    }
    return true;
}

// The chunks whose caches depend on cell (x, y, z): the chunk holding it and, for a cell on a chunk's side, the chunk
// across that side (whether its faces there are exposed, or its boxes' faces closed, depends on this cell). Written to
// `out` (at most 4); returns how many.
static int ChunksOfCell(const MatterGrid *grid, int x, int y, int z, int out[4])
{
    const int chunk[3] = {x >> MATTER_CHUNK_SHIFT, y >> MATTER_CHUNK_SHIFT, z >> MATTER_CHUNK_SHIFT};
    const int local[3] = {x & MATTER_CHUNK_MASK, y & MATTER_CHUNK_MASK, z & MATTER_CHUNK_MASK};
    const int chunks[3] = {grid->chunks_x, grid->chunks_y, grid->chunks_z};
    int count = 0;
    out[count++] = ((chunk[2] * grid->chunks_y) + chunk[1]) * grid->chunks_x + chunk[0];
    for (int a = 0; a < 3; a++)
    {
        int across[3] = {chunk[0], chunk[1], chunk[2]};
        if (local[a] == 0 && chunk[a] > 0)
        {
            across[a] = chunk[a] - 1;
        }
        else if (local[a] == MATTER_CHUNK_MASK && chunk[a] + 1 < chunks[a])
        {
            across[a] = chunk[a] + 1;
        }
        else
        {
            continue;
        }
        out[count++] = ((across[2] * grid->chunks_y) + across[1]) * grid->chunks_x + across[0];
    }
    return count;
}

// Mark the caches that depend on cell (x, y, z) (ChunksOfCell) as dirty: the quads always, and the collision boxes when
// the cell gained or lost matter (`solidity_changed`; they do not depend on materials). Nothing before a cache exists.
static void MarkCachesDirty(MatterGrid *grid, int x, int y, int z, bool solidity_changed)
{
    // The hull cache: only the cell's own chunk (a chunk's furthest cells depend on its cells alone).
    if (solidity_changed && grid->hull_chunks)
    {
        grid->hull_chunks[(((z >> MATTER_CHUNK_SHIFT) * grid->chunks_y) + (y >> MATTER_CHUNK_SHIFT)) * grid->chunks_x +
                          (x >> MATTER_CHUNK_SHIFT)]
            .dirty = true;
    }
    const bool collision = solidity_changed && grid->collision;
    if (!grid->meshes && !collision)
    {
        return;
    }
    int chunks[4];
    const int count = ChunksOfCell(grid, x, y, z, chunks);
    for (int i = 0; i < count; i++)
    {
        if (grid->meshes)
        {
            grid->meshes[chunks[i]].dirty = true;
        }
        if (collision)
        {
            grid->collision[chunks[i]].dirty = true;
        }
    }
}

bool MatterGrid_SetMaterial(MatterGrid *grid, int x, int y, int z, int material)
{
    if (x < 0 || y < 0 || z < 0 || x >= grid->dim_x || y >= grid->dim_y || z >= grid->dim_z || material < 0 ||
        material > MATTER_GRID_MAX_MATERIAL)
    {
        return false;
    }
    const int before = MatterGrid_MaterialAt(grid, x, y, z);
    if (before == material)
    {
        return true; // Already so: nothing changes
    }
    MatterChunk *chunk = (MatterChunk *)MatterGrid_ChunkOf(grid, x, y, z);
    const int cx = x >> MATTER_CHUNK_SHIFT, cy = y >> MATTER_CHUNK_SHIFT, cz = z >> MATTER_CHUNK_SHIFT;
    const int delta = (material != MATTER_NO_MATERIAL) - (before != MATTER_NO_MATERIAL);
    const int after = chunk->count + delta;
    if (after == 0 || chunk->capacity == 1)
    {
        // EMPTY now, or a one-cell chunk (always EMPTY or UNIFORM): the record alone says what it holds.
        if (chunk->cells)
        {
            Deallocate((void **)&chunk->cells, CHUNK_CELL_BYTES);
        }
        chunk->material = (uint8_t)material;
    }
    else
    {
        // MIXED, at least until this change: write the cell's byte. A chunk that ends full of this one material turns
        // UNIFORM (its bytes freed); a full chunk of several materials stays MIXED.
        if (!chunk->cells && !GiveChunkCells(grid, chunk, cx, cy, cz))
        {
            LOG_WARN("MATTER GRID: out of memory changing a cell; it is left as it was\n");
            return false;
        }
        chunk->cells[MatterChunk_Place(x, y, z)] = (uint8_t)material;
        if (after == chunk->capacity && ChunkAllMaterial(grid, chunk, cx, cy, cz, material))
        {
            Deallocate((void **)&chunk->cells, CHUNK_CELL_BYTES);
            chunk->material = (uint8_t)material;
        }
    }
    chunk->count = (uint16_t)after;
    grid->solid_count += delta;
    grid->revision++;
    if (delta > 0)
    {
        grid->hull_known = false; // A cell gained matter: it may reach further than the remembered hull
    }
    MarkCachesDirty(grid, x, y, z, delta != 0);
    return true;
}

// Whether matter cell (x, y, z) is on the surface: a face neighbour is empty or outside the grid. A one-deep grid looks
// at its in-plane neighbours only (its two flat faces are always open).
static bool OnSurface(const MatterGrid *grid, int x, int y, int z)
{
    static const int step[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const int directions = (grid->dim_z == 1) ? 4 : 6;
    for (int d = 0; d < directions; d++)
    {
        if (!MatterGrid_IsSolid(grid, x + step[d][0], y + step[d][1], z + step[d][2]))
        {
            return true;
        }
    }
    return false;
}

int MatterGrid_PaintSphere(MatterGrid *grid, Vector3d centre, float radius, int material, bool surface_only)
{
    if (!grid || material < 1 || material > MATTER_GRID_MAX_MATERIAL || !(radius > 0.0f) || !isfinite(radius) ||
        !isfinite(centre.x) || !isfinite(centre.y) || !isfinite(centre.z))
    {
        return 0;
    }
    // The cells the sphere can reach (clamped as floats first, so a far-off centre cannot overflow the conversion).
    const float at[3] = {centre.x, centre.y, centre.z};
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int lo[3], hi[3];
    for (int a = 0; a < 3; a++)
    {
        lo[a] = (int)floorf(ClampFloat((at[a] - radius - origin[a]) / grid->cell_size, 0.0f, (float)dims[a]));
        hi[a] = (int)floorf(ClampFloat((at[a] + radius - origin[a]) / grid->cell_size, -1.0f, (float)(dims[a] - 1)));
    }
    const float radius_squared = radius * radius;
    int changed = 0;
    for (int z = lo[2]; z <= hi[2]; z++)
    {
        const float dz = origin[2] + (((float)z + 0.5f) * grid->cell_size) - at[2];
        for (int y = lo[1]; y <= hi[1]; y++)
        {
            const float dy = origin[1] + (((float)y + 0.5f) * grid->cell_size) - at[1];
            for (int x = lo[0]; x <= hi[0]; x++)
            {
                const float dx = origin[0] + (((float)x + 0.5f) * grid->cell_size) - at[0];
                const int before = MatterGrid_MaterialAt(grid, x, y, z);
                if (before == MATTER_NO_MATERIAL || before == material ||
                    (dx * dx) + (dy * dy) + (dz * dz) > radius_squared || (surface_only && !OnSurface(grid, x, y, z)))
                {
                    continue;
                }
                changed += MatterGrid_SetMaterial(grid, x, y, z, material) ? 1 : 0;
            }
        }
    }
    return changed;
}

int MatterGrid_RemapMaterials(MatterGrid *grid, const int map[MATTER_GRID_MAX_MATERIAL + 1])
{
    int changed = 0;
    for (int z = 0; grid && z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                const MatterChunk *chunk = MatterGrid_ChunkOf(grid, x, y, z);
                if (chunk->count == 0)
                {
                    x |= MATTER_CHUNK_MASK; // An EMPTY chunk's row: skip to its last cell (the loop's ++ moves on)
                    continue;
                }
                const int before = MatterGrid_MaterialAt(grid, x, y, z);
                const int after = (before != MATTER_NO_MATERIAL) ? map[before] : MATTER_NO_MATERIAL;
                if (after != before && after >= 1 && after <= MATTER_GRID_MAX_MATERIAL)
                {
                    changed += MatterGrid_SetMaterial(grid, x, y, z, after) ? 1 : 0;
                }
            }
        }
    }
    return changed;
}

bool MatterGrid_Set(MatterGrid *grid, int x, int y, int z, bool solid)
{
    if (x < 0 || y < 0 || z < 0 || x >= grid->dim_x || y >= grid->dim_y || z >= grid->dim_z)
    {
        return false;
    }
    if (MatterGrid_CellAt(grid, x, y, z) == solid)
    {
        return true; // Already so (a solid cell keeps its material)
    }
    return MatterGrid_SetMaterial(grid, x, y, z, solid ? 1 : MATTER_NO_MATERIAL);
}

size_t MatterGrid_StorageBytes(const MatterGrid *grid)
{
    const int chunk_count = MatterGrid_ChunkCount(grid);
    size_t bytes = (size_t)chunk_count * sizeof(MatterChunk);
    for (int c = 0; c < chunk_count; c++)
    {
        bytes += grid->chunks[c].cells ? CHUNK_CELL_BYTES : 0;
    }
    return bytes;
}

// The smallest box (cell indices, inclusive) holding every cell for which `keep` is true; false when there is none.
// With labels == NULL a cell is kept when it holds matter, otherwise when its label equals `label`.
static bool CellBounds(const MatterGrid *grid, const int *labels, int label, int low[3], int high[3])
{
    low[0] = grid->dim_x; low[1] = grid->dim_y; low[2] = grid->dim_z;
    high[0] = high[1] = high[2] = -1;
    // Visited chunk by chunk: EMPTY chunks are skipped, and a FULL one (when matter is what counts) adds its whole box.
    for (int cz = 0; cz < grid->chunks_z; cz++)
    {
        for (int cy = 0; cy < grid->chunks_y; cy++)
        {
            for (int cx = 0; cx < grid->chunks_x; cx++)
            {
                const MatterChunk *chunk = &grid->chunks[((cz * grid->chunks_y) + cy) * grid->chunks_x + cx];
                if (chunk->count == 0)
                {
                    continue; // No matter, so no label either
                }
                int lo[3], hi[3];
                ChunkCells(grid, cx, cy, cz, lo, hi);
                if (!labels && !chunk->cells)
                {
                    for (int a = 0; a < 3; a++)
                    {
                        low[a] = (lo[a] < low[a]) ? lo[a] : low[a];
                        high[a] = (hi[a] - 1 > high[a]) ? hi[a] - 1 : high[a];
                    }
                    continue;
                }
                for (int z = lo[2]; z < hi[2]; z++)
                {
                    for (int y = lo[1]; y < hi[1]; y++)
                    {
                        for (int x = lo[0]; x < hi[0]; x++)
                        {
                            const bool keep = labels ? (labels[MatterGrid_Index(grid, x, y, z)] == label)
                                                     : MatterGrid_CellAt(grid, x, y, z);
                            if (!keep)
                            {
                                continue;
                            }
                            low[0] = (x < low[0]) ? x : low[0]; high[0] = (x > high[0]) ? x : high[0];
                            low[1] = (y < low[1]) ? y : low[1]; high[1] = (y > high[1]) ? y : high[1];
                            low[2] = (z < low[2]) ? z : low[2]; high[2] = (z > high[2]) ? z : high[2];
                        }
                    }
                }
            }
        }
    }
    return high[0] >= 0;
}

// A new grid holding the cells of `grid` inside the box low .. high (inclusive) that pass the same test as CellBounds,
// with the origin moved so each keeps its place. MATTER_NO_GRID when memory runs out.
static MatterGridId CopyBox(const MatterGrid *grid, const int *labels, int label, const int low[3], const int high[3])
{
    const float size = grid->cell_size;
    const Vector3d origin = {grid->origin.x + (float)low[0] * size, grid->origin.y + (float)low[1] * size,
                             grid->origin.z + (float)low[2] * size};
    const MatterGridId id = MatterGrid_Create(high[0] - low[0] + 1, high[1] - low[1] + 1, high[2] - low[2] + 1, size, origin);
    MatterGrid *copy = MatterGrid_Get(id);
    if (!copy)
    {
        return MATTER_NO_GRID;
    }
    for (int z = low[2]; z <= high[2]; z++)
    {
        for (int y = low[1]; y <= high[1]; y++)
        {
            for (int x = low[0]; x <= high[0]; x++)
            {
                if (labels ? (labels[MatterGrid_Index(grid, x, y, z)] == label) : MatterGrid_CellAt(grid, x, y, z))
                {
                    // The cell keeps its material in the copy.
                    MatterGrid_SetMaterial(copy, x - low[0], y - low[1], z - low[2], MatterGrid_MaterialAt(grid, x, y, z));
                }
            }
        }
    }
    return id;
}

bool MatterGrid_Trim(MatterGrid *grid)
{
    int low[3], high[3];
    if (!CellBounds(grid, NULL, 0, low, high))
    {
        return false;
    }
    if (low[0] == 0 && low[1] == 0 && low[2] == 0 && high[0] == grid->dim_x - 1 && high[1] == grid->dim_y - 1 &&
        high[2] == grid->dim_z - 1)
    {
        return true; // Already tight
    }
    // The tight copy is made as a grid of its own, then its cells and box replace this grid's (the store slot, and so
    // the id, stays the same).
    const MatterGridId copy_id = CopyBox(grid, NULL, 0, low, high);
    MatterGrid *copy = MatterGrid_Get(copy_id);
    if (!copy)
    {
        return true; // No memory: left as it was (still valid, only roomier)
    }
    FreeMeshes(grid);    // The chunks are laid out afresh, so the quad cache starts over
    FreeCollision(grid); // And so does the collision box cache
    FreeHullCache(grid); // And the hull cache
    FreeChunks(&grid->chunks, MatterGrid_ChunkCount(grid));
    grid->chunks = copy->chunks;
    grid->chunks_x = copy->chunks_x;
    grid->chunks_y = copy->chunks_y;
    grid->chunks_z = copy->chunks_z;
    grid->dim_x = copy->dim_x;
    grid->dim_y = copy->dim_y;
    grid->dim_z = copy->dim_z;
    grid->origin = copy->origin;
    grid->revision++;
    // The remembered hull cells move with the cells (the box now starts at `low`); every one is inside it, as it holds
    // matter, or the hull is no longer known anyway.
    for (int d = 0; grid->hull_known && d < 14; d++)
    {
        for (int a = 0; a < 3; a++)
        {
            grid->hull_cells[d][a] -= low[a];
        }
    }
    copy->chunks = NULL; // Handed over: the copy is freed without them
    MatterGrid_Release(copy_id);
    return true;
}

// Label matter cell (x, y, z), not yet labelled, with `label` and queue it to spread further. A cell of a FULL chunk
// claims the whole chunk at once (a full chunk is connected inside itself): all its cells are labelled, and only those
// on its outer layer are queued, since an inner cell's neighbours are all in the chunk and already labelled.
static void ClaimCell(const MatterGrid *grid, int x, int y, int z, int label, int *labels, int *queue, int *tail)
{
    const MatterChunk *chunk = MatterGrid_ChunkOf(grid, x, y, z);
    if (chunk->cells)
    {
        const int index = MatterGrid_Index(grid, x, y, z);
        labels[index] = label;
        queue[(*tail)++] = index;
        return;
    }
    int lo[3], hi[3];
    ChunkCells(grid, x >> MATTER_CHUNK_SHIFT, y >> MATTER_CHUNK_SHIFT, z >> MATTER_CHUNK_SHIFT, lo, hi);
    // A side on the grid's own edge leads nowhere, so its layer is only queued when the grid goes on past it (this keeps
    // a one-deep plate from queueing every cell through its two flat sides).
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int open_lo[3], open_hi[3]; // The layer's coordinate on each side, or -1 for a side on the grid's edge
    for (int a = 0; a < 3; a++)
    {
        open_lo[a] = (lo[a] > 0) ? lo[a] : -1;
        open_hi[a] = (hi[a] < dims[a]) ? hi[a] - 1 : -1;
    }
    for (int cz = lo[2]; cz < hi[2]; cz++)
    {
        for (int cy = lo[1]; cy < hi[1]; cy++)
        {
            const bool outer_row = cz == open_lo[2] || cz == open_hi[2] || cy == open_lo[1] || cy == open_hi[1];
            int index = MatterGrid_Index(grid, lo[0], cy, cz);
            for (int cx = lo[0]; cx < hi[0]; cx++, index++)
            {
                labels[index] = label;
                if (outer_row || cx == open_lo[0] || cx == open_hi[0])
                {
                    queue[(*tail)++] = index;
                }
            }
        }
    }
}

int MatterGrid_LabelIslands(const MatterGrid *grid, int *labels)
{
    const int count = MatterGrid_CellCount(grid);
    int *queue = (int *)TryAllocateBytes((size_t)count * sizeof(int)); // Cells waiting to spread their label
    if (!queue)
    {
        return -1;
    }
    for (int i = 0; i < count; i++)
    {
        labels[i] = 0;
    }
    // Flood fill (breadth first) from each matter cell not yet labelled, across the six face neighbours. Seeds are found
    // row by row (x fastest), skipping the row segments of EMPTY chunks.
    static const int step[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    int islands = 0;
    for (int sz = 0; sz < grid->dim_z; sz++)
    {
        for (int sy = 0; sy < grid->dim_y; sy++)
        {
            for (int sx = 0; sx < grid->dim_x; sx++)
            {
                const MatterChunk *chunk = MatterGrid_ChunkOf(grid, sx, sy, sz);
                if (chunk->count == 0)
                {
                    sx |= MATTER_CHUNK_MASK; // Last cell of the chunk's row; the loop's ++ moves past it
                    continue;
                }
                if (labels[MatterGrid_Index(grid, sx, sy, sz)] || (chunk->cells && !MatterGrid_CellAt(grid, sx, sy, sz)))
                {
                    continue;
                }
                islands++;
                int head = 0, tail = 0;
                ClaimCell(grid, sx, sy, sz, islands, labels, queue, &tail);
                while (head < tail)
                {
                    const int index = queue[head++];
                    const int x = index % grid->dim_x;
                    const int y = (index / grid->dim_x) % grid->dim_y;
                    const int z = index / (grid->dim_x * grid->dim_y);
                    for (int s = 0; s < 6; s++)
                    {
                        const int nx = x + step[s][0], ny = y + step[s][1], nz = z + step[s][2];
                        if (!MatterGrid_IsSolid(grid, nx, ny, nz) || labels[MatterGrid_Index(grid, nx, ny, nz)])
                        {
                            continue;
                        }
                        ClaimCell(grid, nx, ny, nz, islands, labels, queue, &tail);
                    }
                }
            }
        }
    }
    Deallocate((void **)&queue, (size_t)count * sizeof(int));
    return islands;
}

MatterGridId MatterGrid_Extract(const MatterGrid *grid, const int *labels, int label)
{
    int low[3], high[3];
    if (!CellBounds(grid, labels, label, low, high))
    {
        return MATTER_NO_GRID;
    }
    return CopyBox(grid, labels, label, low, high);
}

// How far the cell interval [low, high] (in lengths from the origin) overlaps old cell `index` of size `size`.
static float Overlap(float low, float high, int index, float size)
{
    const float lo = fmaxf(low, (float)index * size);
    const float hi = fminf(high, (float)(index + 1) * size);
    return (hi > lo) ? (hi - lo) : 0.0f;
}

int MatterGrid_MajorityMaterial(const float amount[MATTER_GRID_MAX_MATERIAL + 1])
{
    int best = MATTER_NO_MATERIAL;
    for (int material = 1; material <= MATTER_GRID_MAX_MATERIAL; material++)
    {
        // Strictly more wins, so a tie goes to the lower-numbered material (the same answer every time).
        if (amount[material] > 0.0f && (best == MATTER_NO_MATERIAL || amount[material] > amount[best]))
        {
            best = material;
        }
    }
    return best;
}

int MatterGrid_DominantMaterial(const MatterGrid *grid)
{
    int counts[MATTER_GRID_MAX_MATERIAL + 1] = {0};
    for (int c = 0; grid && c < MatterGrid_ChunkCount(grid); c++)
    {
        const MatterChunk *chunk = &grid->chunks[c];
        if (!chunk->cells)
        {
            counts[chunk->material] += (chunk->count != 0) ? chunk->count : 0;
            continue;
        }
        for (int i = 0; i < MATTER_CHUNK_CELLS; i++)
        {
            counts[chunk->cells[i]]++;
        }
    }
    int best = MATTER_NO_MATERIAL;
    for (int material = 1; material <= MATTER_GRID_MAX_MATERIAL; material++)
    {
        // Strictly more wins, so a tie goes to the lower-numbered material.
        if (counts[material] > 0 && (best == MATTER_NO_MATERIAL || counts[material] > counts[best]))
        {
            best = material;
        }
    }
    return best;
}
MatterGridId MatterGrid_Resample(const MatterGrid *grid, float new_size)
{
    if (!CellSizeIsValid(new_size))
    {
        return MATTER_NO_GRID;
    }
    const float old_size = grid->cell_size;
    const int old_dim[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int new_dim[3];
    for (int axis = 0; axis < 3; axis++)
    {
        // The same extent in new cells, rounded up (the tolerance keeps an exact multiple from gaining a cell).
        new_dim[axis] = (int)ceilf((float)old_dim[axis] * old_size / new_size - MATTER_CEIL_TOLERANCE);
        if (new_dim[axis] < 1)
        {
            new_dim[axis] = 1;
        }
    }
    // Checked before allocating, in 64 bits.
    if ((long long)new_dim[0] * new_dim[1] * new_dim[2] > MATTER_MAX_CELLS)
    {
        return MATTER_NO_GRID;
    }
    // Centre the new grid over the old one: whole new cells overshoot the old extent by up to a cell along each axis,
    // and that overshoot is split evenly between both ends (anchoring at the old corner would put all of it on the
    // +x, +y, +z ends, where the half-volume rule then drops cells that only partly hold matter, so coarsening would
    // be lopsided and shift the shape). `shift` is how far the new grid starts before the old one, per axis. A finer
    // size by a whole ratio has no overshoot, so its shift is 0 and the shape is kept exactly.
    float shift[3];
    for (int axis = 0; axis < 3; axis++)
    {
        shift[axis] = 0.5f * (((float)new_dim[axis] * new_size) - ((float)old_dim[axis] * old_size));
    }
    const Vector3d new_origin = {grid->origin.x - shift[0], grid->origin.y - shift[1], grid->origin.z - shift[2]};
    const MatterGridId id = MatterGrid_Create(new_dim[0], new_dim[1], new_dim[2], new_size, new_origin);
    MatterGrid *out = MatterGrid_Get(id);
    if (!out)
    {
        return MATTER_NO_GRID;
    }
    const float new_volume = new_size * new_size * new_size;
    for (int nz = 0; nz < new_dim[2]; nz++)
    {
        for (int ny = 0; ny < new_dim[1]; ny++)
        {
            for (int nx = 0; nx < new_dim[0]; nx++)
            {
                // The old cells this new cell overlaps along each axis (a range, from where its interval starts and ends).
                // Its interval is measured from the OLD origin, so the shift is taken off (it can start before 0).
                const float lo[3] = {((float)nx * new_size) - shift[0], ((float)ny * new_size) - shift[1],
                                     ((float)nz * new_size) - shift[2]};
                int first[3], last[3];
                for (int axis = 0; axis < 3; axis++)
                {
                    first[axis] = (int)floorf(lo[axis] / old_size + MATTER_CEIL_TOLERANCE);
                    last[axis] = (int)ceilf((lo[axis] + new_size) / old_size - MATTER_CEIL_TOLERANCE) - 1;
                    first[axis] = (first[axis] < 0) ? 0 : first[axis];
                    last[axis] = (last[axis] >= old_dim[axis]) ? old_dim[axis] - 1 : last[axis];
                }
                // Fast paths from the chunks under it: all EMPTY, it gets no matter; all UNIFORM in one material, every
                // old cell under it holds that material, so the covered volume is the product of the overlaps summed
                // along each axis (no cell is read).
                int material_all = -1; // -1: no chunk seen yet; -2: the chunks differ (or any is MIXED)
                for (int cz = first[2] >> MATTER_CHUNK_SHIFT; material_all != -2 && cz <= last[2] >> MATTER_CHUNK_SHIFT; cz++)
                {
                    for (int cy = first[1] >> MATTER_CHUNK_SHIFT; material_all != -2 && cy <= last[1] >> MATTER_CHUNK_SHIFT; cy++)
                    {
                        for (int cx = first[0] >> MATTER_CHUNK_SHIFT; material_all != -2 && cx <= last[0] >> MATTER_CHUNK_SHIFT; cx++)
                        {
                            const MatterChunk *chunk = &grid->chunks[((cz * grid->chunks_y) + cy) * grid->chunks_x + cx];
                            const int material = chunk->cells ? -2 : chunk->material; // EMPTY chunks have material 0
                            material_all = (material_all == -1 || material_all == material) ? material : -2;
                        }
                    }
                }
                if (material_all == MATTER_NO_MATERIAL)
                {
                    continue; // Only EMPTY chunks: no matter here
                }
                if (material_all > 0)
                {
                    float along[3] = {0.0f, 0.0f, 0.0f};
                    for (int axis = 0; axis < 3; axis++)
                    {
                        for (int o = first[axis]; o <= last[axis]; o++)
                        {
                            along[axis] += Overlap(lo[axis], lo[axis] + new_size, o, old_size);
                        }
                    }
                    if ((along[0] * along[1] * along[2]) / new_volume >= MATTER_HALF_VOLUME)
                    {
                        MatterGrid_SetMaterial(out, nx, ny, nz, material_all);
                    }
                    continue;
                }
                // The volume of old matter inside it (each old cell's overlap along x, y and z multiplied), in total and
                // per material.
                float covered = 0.0f;
                float by_material[MATTER_GRID_MAX_MATERIAL + 1] = {0.0f};
                for (int oz = first[2]; oz <= last[2]; oz++)
                {
                    const float dz = Overlap(lo[2], lo[2] + new_size, oz, old_size);
                    for (int oy = first[1]; oy <= last[1]; oy++)
                    {
                        const float dy = Overlap(lo[1], lo[1] + new_size, oy, old_size);
                        for (int ox = first[0]; ox <= last[0]; ox++)
                        {
                            const int material = MatterGrid_MaterialAt(grid, ox, oy, oz);
                            if (material != MATTER_NO_MATERIAL)
                            {
                                const float part = Overlap(lo[0], lo[0] + new_size, ox, old_size) * dy * dz;
                                covered += part;
                                by_material[material] += part;
                            }
                        }
                    }
                }
                if (covered / new_volume >= MATTER_HALF_VOLUME)
                {
                    MatterGrid_SetMaterial(out, nx, ny, nz, MatterGrid_MajorityMaterial(by_material));
                }
            }
        }
    }
    // A result with no matter is refused; the rest is trimmed to its matter.
    if (out->solid_count == 0)
    {
        MatterGrid_Release(id);
        return MATTER_NO_GRID;
    }
    MatterGrid_Trim(out);
    return id;
}

MatterGridId MatterGrid_FromRegion(Vector3d low, Vector3d high, float cell_size, bool flat,
                                   bool (*contains)(void *context, Vector3d centre), void *context)
{
    // The lattice: from the minimum corner, whole cells to cover the box (the tolerance keeps an exact multiple from
    // gaining a cell), one cell deep when flat.
    const float extent[3] = {high.x - low.x, high.y - low.y, high.z - low.z};
    int dim[3];
    for (int axis = 0; axis < 3; axis++)
    {
        dim[axis] = (int)fmaxf(1.0f, ceilf((extent[axis] / cell_size) - MATTER_CEIL_TOLERANCE));
    }
    if (flat)
    {
        dim[2] = 1;
    }
    if ((long long)dim[0] * dim[1] * dim[2] > MATTER_MAX_CELLS)
    {
        if (flat)
        {
            LOG_WARN("MATTER: %d x %d cells at size %.3f is over the limit of %d; choose a larger cell size\n", dim[0],
                     dim[1], cell_size, MATTER_MAX_CELLS);
        }
        else
        {
            LOG_WARN("MATTER: %d x %d x %d cells at size %.3f is over the limit of %d; choose a larger cell size\n",
                     dim[0], dim[1], dim[2], cell_size, MATTER_MAX_CELLS);
        }
        return MATTER_NO_GRID;
    }
    const MatterGridId id = MatterGrid_Create(dim[0], dim[1], dim[2], cell_size, low);
    MatterGrid *grid = MatterGrid_Get(id);
    if (!grid)
    {
        return MATTER_NO_GRID;
    }
    // A cell holds matter when the caller's test is true at its centre.
    for (int z = 0; z < dim[2]; z++)
    {
        for (int y = 0; y < dim[1]; y++)
        {
            for (int x = 0; x < dim[0]; x++)
            {
                const Vector3d centre = {low.x + (cell_size * ((float)x + 0.5f)), low.y + (cell_size * ((float)y + 0.5f)),
                                         low.z + (cell_size * ((float)z + 0.5f))};
                if (contains(context, centre))
                {
                    MatterGrid_Set(grid, x, y, z, true);
                }
            }
        }
    }
    // Shrink the lattice to the cells that hold matter now (the box's edge layers can be empty when their centres fall
    // just outside the shape), so the first break does not pay for trimming the whole grid.
    MatterGrid_Trim(grid);
    return id;
}

// Whether every cell of the box lo .. hi (inclusive) with axis `axis` set to `layer` is matter not yet boxed (the slab a
// growing box would take in next along that axis).
static bool SlabRemains(const MatterGrid *grid, const unsigned char *remaining, const int lo[3], const int hi[3],
                        int axis, int layer)
{
    int from[3] = {lo[0], lo[1], lo[2]}, to[3] = {hi[0], hi[1], hi[2]};
    from[axis] = to[axis] = layer;
    for (int z = from[2]; z <= to[2]; z++)
    {
        for (int y = from[1]; y <= to[1]; y++)
        {
            for (int x = from[0]; x <= to[0]; x++)
            {
                if (!remaining[MatterGrid_Index(grid, x, y, z)])
                {
                    return false;
                }
            }
        }
    }
    return true;
}

// Greedy boxes over the matter: the next box starts at the first cell not yet boxed (x fastest, then y, then z) and
// grows along x, then y, then z while every cell it would take in is matter not yet boxed. Boxes are written to `out`
// as body-axes corners; returns how many boxes the matter needs, stopping as soon as that is more than `capacity`
// (nothing is written beyond it).
static int GreedyBoxes(const MatterGrid *grid, unsigned char *remaining, MatterBox *out, int capacity)
{
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    const float s = grid->cell_size;
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    int boxes = 0;
    for (int z = 0; z < dims[2]; z++)
    {
        for (int y = 0; y < dims[1]; y++)
        {
            const unsigned char *row = &remaining[MatterGrid_Index(grid, 0, y, z)];
            for (int x = 0; x < dims[0]; x++)
            {
                if (!row[x])
                {
                    continue;
                }
                // Grow along each axis in turn (first a run, then a whole row of it, then a whole slab).
                int lo[3] = {x, y, z}, hi[3] = {x, y, z};
                for (int axis = 0; axis < 3; axis++)
                {
                    while (hi[axis] + 1 < dims[axis] && SlabRemains(grid, remaining, lo, hi, axis, hi[axis] + 1))
                    {
                        hi[axis]++;
                    }
                }
                // Take the box's cells out of the matter still to be boxed.
                for (int z = lo[2]; z <= hi[2]; z++)
                {
                    for (int y = lo[1]; y <= hi[1]; y++)
                    {
                        for (int x = lo[0]; x <= hi[0]; x++)
                        {
                            remaining[MatterGrid_Index(grid, x, y, z)] = 0;
                        }
                    }
                }
                if (boxes < capacity)
                {
                    MatterBox *box = &out[boxes];
                    box->low = (Vector3d){origin[0] + (s * (float)lo[0]), origin[1] + (s * (float)lo[1]),
                                          origin[2] + (s * (float)lo[2])};
                    box->high = (Vector3d){origin[0] + (s * (float)(hi[0] + 1)), origin[1] + (s * (float)(hi[1] + 1)),
                                           origin[2] + (s * (float)(hi[2] + 1))};
                }
                boxes++;
                if (boxes > capacity)
                {
                    return boxes; // Too many already: the caller only asks whether they fit
                }
            }
        }
    }
    return boxes;
}

// Write the grid's cells into `out` (one byte per cell at its linear index, 1 matter), chunk by chunk: EMPTY chunks
// stay 0 and each row of a FULL chunk is one MemorySet. `out` must start zeroed.
static void CellsToBytes(const MatterGrid *grid, unsigned char *out)
{
    for (int cz = 0; cz < grid->chunks_z; cz++)
    {
        for (int cy = 0; cy < grid->chunks_y; cy++)
        {
            for (int cx = 0; cx < grid->chunks_x; cx++)
            {
                const MatterChunk *chunk = &grid->chunks[((cz * grid->chunks_y) + cy) * grid->chunks_x + cx];
                if (chunk->count == 0)
                {
                    continue;
                }
                int lo[3], hi[3];
                ChunkCells(grid, cx, cy, cz, lo, hi);
                for (int z = lo[2]; z < hi[2]; z++)
                {
                    for (int y = lo[1]; y < hi[1]; y++)
                    {
                        unsigned char *row = &out[MatterGrid_Index(grid, lo[0], y, z)];
                        if (!chunk->cells)
                        {
                            MemorySet(row, 1, (size_t)(hi[0] - lo[0]));
                            continue;
                        }
                        for (int x = lo[0]; x < hi[0]; x++)
                        {
                            row[x - lo[0]] = MatterGrid_CellAt(grid, x, y, z) ? 1 : 0;
                        }
                    }
                }
            }
        }
    }
}

// The 14 directions the hull is taken in (the six axes and the eight diagonals), as whole numbers of each axis.
static const int kHullDirections[14][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},
                                           {0, 0, -1}, {1, 1, 1},  {1, 1, -1}, {1, -1, 1}, {1, -1, -1},
                                           {-1, 1, 1}, {-1, 1, -1}, {-1, -1, 1}, {-1, -1, -1}};

// How far cell (x, y, z) reaches in hull direction d, in cell units (whole numbers): its furthest corner (the far side
// on each axis the direction points along, the near side on the rest) along the direction. The reach in the body's
// axes is the grid origin's along the direction plus the cell size times this, so for every grid position and size the
// cells compare as these numbers do.
static int HullReach(int d, int x, int y, int z)
{
    const int *dir = kHullDirections[d];
    return (dir[0] * (x + (dir[0] > 0 ? 1 : 0))) + (dir[1] * (y + (dir[1] > 0 ? 1 : 0))) +
           (dir[2] * (z + (dir[2] > 0 ? 1 : 0)));
}

// Find chunk `c`'s furthest cell in each hull direction into `entry` (its linear index; -1 for an EMPTY chunk). Equal
// reaches keep the lower linear index, the cell a plain x, y, z scan of the whole grid would keep.
static void HullOfChunk(const MatterGrid *grid, int c, MatterChunkHull *entry)
{
    const MatterChunk *chunk = &grid->chunks[c];
    for (int d = 0; d < 14; d++)
    {
        entry->cell[d] = -1;
    }
    entry->dirty = false;
    if (chunk->count == 0)
    {
        return; // EMPTY: nothing to reach
    }
    int lo[3], hi[3];
    ChunkCells(grid, c % grid->chunks_x, (c / grid->chunks_x) % grid->chunks_y, c / (grid->chunks_x * grid->chunks_y), lo,
               hi);
    int best[14];
    if (!chunk->cells)
    {
        // UNIFORM (every cell matter): its furthest cell in each direction is at its far side along the axes the
        // direction points along and its near side along the rest (also the lowest index of the ties).
        for (int d = 0; d < 14; d++)
        {
            const int x = (kHullDirections[d][0] > 0) ? hi[0] - 1 : lo[0];
            const int y = (kHullDirections[d][1] > 0) ? hi[1] - 1 : lo[1];
            const int z = (kHullDirections[d][2] > 0) ? hi[2] - 1 : lo[2];
            entry->cell[d] = MatterGrid_Index(grid, x, y, z);
        }
        return;
    }
    // MIXED: row by row. A row (y, z) of the chunk is 16 bytes (x the byte), and a direction's reach
    // along x depends only on whether it points +x (the row's highest cell holding matter is its furthest), -x or not
    // along x (its lowest: furthest, or of equal reach the lowest index). So each row offers one cell per direction,
    // and the rows are taken in linear order (the first of equal reaches is the lowest index).
    for (int z = lo[2]; z < hi[2]; z++)
    {
        for (int y = lo[1]; y < hi[1]; y++)
        {
            const uint8_t *row = &chunk->cells[MatterChunk_Place(0, y, z)];
            if (RowIsEmpty(row))
            {
                continue;
            }
            int lowest = -1, highest = -1; // Chunk-relative x of the row's first and last cell holding matter
            for (int x = 0; x < hi[0] - lo[0]; x++)
            {
                if (row[x])
                {
                    lowest = (lowest < 0) ? x : lowest;
                    highest = x;
                }
            }
            if (lowest < 0)
            {
                continue;
            }
            for (int d = 0; d < 14; d++)
            {
                const int x = lo[0] + ((kHullDirections[d][0] > 0) ? highest : lowest);
                const int reach = HullReach(d, x, y, z);
                if (entry->cell[d] < 0 || reach > best[d])
                {
                    best[d] = reach;
                    entry->cell[d] = MatterGrid_Index(grid, x, y, z);
                }
            }
        }
    }
}

// The matter's one convex piece (MatterGrid_HullPiece, and the bake's fallback): the hull of the matter's extreme cell
// corners in 14 directions (the six axes, the eight diagonals), written to *out_piece. False when the corners span no
// volume or the solid store is out of memory.
//
// HULL CACHE. Each chunk keeps its own furthest cell in each direction (MatterChunkHull), worked out again only when a
// cell of it gained or lost matter (MarkCachesDirty). The hull then compares the chunks' cells rather than scanning
// every cell: a break that chips a block's corner costs the chunks it touched, not the whole block. Cells are kept as
// indices and compared by their whole-number reach (HullReach), so the cache survives the grid's origin moving with its
// centre of mass, and the result is exactly the scan's.
static bool HullPiece(const MatterGrid *grid, Body3dPiece *out_piece)
{
    // The cache is a memo of what the cells already say, so it is kept through a cast on the otherwise read-only grid.
    MatterGrid *memo = (MatterGrid *)grid;
    const int chunk_count = MatterGrid_ChunkCount(grid);
    if (!memo->hull_chunks)
    {
        memo->hull_chunks = (MatterChunkHull *)TryAllocateBytes((size_t)chunk_count * sizeof(MatterChunkHull));
        for (int c = 0; memo->hull_chunks && c < chunk_count; c++)
        {
            memo->hull_chunks[c].dirty = true; // First use: every chunk is worked out
        }
    }
    static MatterChunkHull scratch; // Without memory for the cache, each chunk is worked out here and not kept
    int best_index[14];
    int best_reach[14];
    for (int d = 0; d < 14; d++)
    {
        best_index[d] = -1;
    }
    for (int c = 0; c < chunk_count; c++)
    {
        MatterChunkHull *entry = memo->hull_chunks ? &memo->hull_chunks[c] : &scratch;
        if (!memo->hull_chunks || entry->dirty)
        {
            HullOfChunk(grid, c, entry);
        }
        for (int d = 0; d < 14; d++)
        {
            const int index = entry->cell[d];
            if (index < 0)
            {
                continue;
            }
            const int x = index % grid->dim_x, y = (index / grid->dim_x) % grid->dim_y, z = index / (grid->dim_x * grid->dim_y);
            const int reach = HullReach(d, x, y, z);
            if (best_index[d] < 0 || reach > best_reach[d] || (reach == best_reach[d] && index < best_index[d]))
            {
                best_reach[d] = reach;
                best_index[d] = index;
            }
        }
    }
    if (best_index[0] < 0)
    {
        return false; // No matter
    }
    // Each direction's furthest corner in the body's axes (the remembered cells change, so they stand only once the
    // piece is made).
    memo->hull_known = false;
    const float s = grid->cell_size;
    Vector3d point[14];
    for (int d = 0; d < 14; d++)
    {
        const int index = best_index[d];
        const int cell[3] = {index % grid->dim_x, (index / grid->dim_x) % grid->dim_y, index / (grid->dim_x * grid->dim_y)};
        point[d] = (Vector3d){grid->origin.x + s * (float)(cell[0] + (kHullDirections[d][0] > 0 ? 1 : 0)),
                              grid->origin.y + s * (float)(cell[1] + (kHullDirections[d][1] > 0 ? 1 : 0)),
                              grid->origin.z + s * (float)(cell[2] + (kHullDirections[d][2] > 0 ? 1 : 0))};
        memo->hull_cells[d][0] = cell[0]; // Remembered for MatterGrid_HullStillHolds
        memo->hull_cells[d][1] = cell[1];
        memo->hull_cells[d][2] = cell[2];
    }
    const Body3dConvexId solid = Body3dConvex_FromPoints(point, 14); // Duplicate corners are merged by the store
    if (solid == BODY3D_NO_CONVEX)
    {
        return false;
    }
    memo->hull_known = true;
    // The corners are in the body's axes, so the piece sits at the origin; Body3d_Make centres it on its own centre.
    *out_piece = (Body3dPiece){.shape = BODY3D_SHAPE_CONVEX, .convex = solid, .orientation = IDENTITY_QUATERNION};
    return true;
}
int MatterGrid_FitBoxes(const MatterGrid *grid, MatterBox *out, int capacity)
{
    if (!grid || grid->solid_count <= 0 || capacity < 1)
    {
        return 0;
    }
    // The boxes are cut from a byte copy of the cells, which the cutting empties.
    const int count = MatterGrid_CellCount(grid);
    unsigned char *remaining = (unsigned char *)TryAllocateBytes((size_t)count);
    if (!remaining)
    {
        return 0;
    }
    CellsToBytes(grid, remaining); // TryAllocateBytes zeroes, as CellsToBytes needs
    const int boxes = GreedyBoxes(grid, remaining, out, capacity);
    Deallocate((void **)&remaining, (size_t)count);
    return (boxes <= capacity) ? boxes : 0;
}
bool MatterGrid_HullPiece(const MatterGrid *grid, Body3dPiece *out_piece)
{
    if (!grid || grid->solid_count <= 0 || !HullPiece(grid, out_piece))
    {
        return false;
    }
    out_piece->role = BODY3D_PIECE_MATTER_HULL; // The derived collider: matter rewrites it, nothing else owns it
    return true;
}
bool MatterGrid_HullStillHolds(const MatterGrid *grid)
{
    if (!grid || !grid->hull_known)
    {
        return false;
    }
    for (int d = 0; d < 14; d++)
    {
        if (!MatterGrid_IsSolid(grid, grid->hull_cells[d][0], grid->hull_cells[d][1], grid->hull_cells[d][2]))
        {
            return false; // A furthest cell went: the hull may have moved in that direction
        }
    }
    return true;
}

int MatterGrid_BakePieces(const MatterGrid *grid, Body3dPiece out_pieces[BODY3D_MAX_PIECES])
{
    if (!grid || grid->solid_count <= 0)
    {
        return 0;
    }
    // Boxes when they fit, each a box piece at its centre in the body's axes.
    MatterBox boxes[BODY3D_MAX_PIECES];
    const int box_count = MatterGrid_FitBoxes(grid, boxes, BODY3D_MAX_PIECES);
    for (int i = 0; i < box_count; i++)
    {
        out_pieces[i] = (Body3dPiece){
            .shape = BODY3D_SHAPE_BOX,
            .half_extents = VectorScale_3d(VectorDiff_3d(boxes[i].high, boxes[i].low), 0.5f),
            .offset = VectorScale_3d(VectorSum_3d(boxes[i].high, boxes[i].low), 0.5f),
            .orientation = IDENTITY_QUATERNION};
    }
    if (box_count > 0)
    {
        return box_count;
    }
    // Too ragged for boxes: the one convex piece. Baked, it is an ordinary piece of the body from now on.
    if (!HullPiece(grid, &out_pieces[0]))
    {
        return 0;
    }
    out_pieces[0].role = BODY3D_PIECE_ORDINARY;
    return 1;
}

bool MatterGrid_RayCast(const MatterGrid *grid, Vector3d origin, Vector3d direction, float max_t, float *out_t)
{
    if (!grid || grid->solid_count <= 0 || !(max_t >= 0.0f))
    {
        return false;
    }
    // The ray in cell units, measured from cell (0, 0, 0)'s minimum corner. Dividing both the origin and the direction
    // by the cell size keeps t meaning the same point, so the t found here is the caller's t.
    const float inv = 1.0f / grid->cell_size;
    const float p[3] = {(origin.x - grid->origin.x) * inv, (origin.y - grid->origin.y) * inv, (origin.z - grid->origin.z) * inv};
    const float d[3] = {direction.x * inv, direction.y * inv, direction.z * inv};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};

    // Clip t to the grid's box (the slab test on each axis): the walk only runs where the ray is inside it.
    float t_in = 0.0f;
    float t_out = max_t;
    for (int a = 0; a < 3; a++)
    {
        if (fabsf(d[a]) <= 1e-12f)
        {
            if (p[a] < 0.0f || p[a] > (float)dims[a])
            {
                return false; // Parallel to this axis's slab and outside it
            }
            continue;
        }
        const float t0 = (0.0f - p[a]) / d[a];
        const float t1 = ((float)dims[a] - p[a]) / d[a];
        t_in = fmaxf(t_in, fminf(t0, t1));
        t_out = fminf(t_out, fmaxf(t0, t1));
    }
    if (t_in > t_out)
    {
        return false; // Misses the box, or meets it beyond max_t
    }

    // Grid traversal (Amanatides and Woo): start in the cell where the ray enters the box, then step into whichever
    // neighbour's shared face the ray crosses first. next[a] is the t of the next face crossing along axis a, and
    // delta[a] the t one whole cell takes along it.
    int cell[3], step[3];
    float next[3], delta[3];
    for (int a = 0; a < 3; a++)
    {
        const int c = (int)floorf(p[a] + (d[a] * t_in));
        cell[a] = (c < 0) ? 0 : ((c >= dims[a]) ? dims[a] - 1 : c); // Clamp: rounding at the entry face
        step[a] = (d[a] > 0.0f) ? 1 : -1;
        if (fabsf(d[a]) <= 1e-12f)
        {
            next[a] = INFINITY;
            delta[a] = INFINITY;
        }
        else
        {
            const float face = (float)(cell[a] + ((d[a] > 0.0f) ? 1 : 0));
            next[a] = (face - p[a]) / d[a];
            delta[a] = fabsf(1.0f / d[a]);
        }
    }
    float t = t_in;
    for (;;)
    {
        if (MatterGrid_CellAt(grid, cell[0], cell[1], cell[2]))
        {
            if (out_t)
            {
                *out_t = t;
            }
            return true;
        }
        // The axis whose face comes first.
        const int a = (next[0] < next[1]) ? ((next[0] < next[2]) ? 0 : 2) : ((next[1] < next[2]) ? 1 : 2);
        t = next[a];
        if (t > t_out)
        {
            return false; // Left the box (or passed max_t) through empty cells only
        }
        cell[a] += step[a];
        if (cell[a] < 0 || cell[a] >= dims[a])
        {
            return false;
        }
        next[a] += delta[a];
    }
}

// The exposed faces of a FULL chunk whose cells are lo .. hi - 1: only its six sides can have any, and each side is
// settled by the chunk beyond it: outside the grid or EMPTY, every cell of the side has a face; FULL, none has; MIXED,
// each cell's neighbour is looked up. Faces are written to `out` from `found` on (counted only when `out` is NULL);
// returns the new count.
// What lies beyond side `d` of a FULL chunk whose cells are lo .. hi - 1, which settles that side's exposed faces.
typedef enum SideState
{
    SIDE_ALL_EXPOSED, // The grid's edge or an EMPTY chunk: every cell of the side has a face
    SIDE_COVERED,     // A FULL chunk: none has
    SIDE_PER_CELL     // A MIXED chunk: each cell's neighbour decides
} SideState;

// The state beyond side `d` (as MatterFace.direction) of the chunk whose cells are lo .. hi - 1.
static SideState ChunkSideState(const MatterGrid *grid, const int lo[3], const int hi[3], int d)
{
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    const int axis = d / 2;
    const int beyond = (d % 2 == 0) ? hi[axis] : lo[axis] - 1; // The layer just past the side
    if (beyond < 0 || beyond >= dims[axis])
    {
        return SIDE_ALL_EXPOSED;
    }
    int probe[3] = {lo[0], lo[1], lo[2]};
    probe[axis] = beyond;
    const MatterChunk *next = MatterGrid_ChunkOf(grid, probe[0], probe[1], probe[2]);
    return next->cells ? SIDE_PER_CELL : (next->count != 0 ? SIDE_COVERED : SIDE_ALL_EXPOSED);
}

static int FullChunkFaces(const MatterGrid *grid, const int lo[3], const int hi[3], MatterFace *out, int found)
{
    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
    {
        const int axis = d / 2;                // Directions come in +/- pairs along x, y, z
        const bool positive = (d % 2) == 0;
        const int side = positive ? hi[axis] - 1 : lo[axis];  // The chunk's layer of cells on this side
        const int beyond = positive ? hi[axis] : lo[axis] - 1; // The layer just past it
        // The other two axes span the side.
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        const SideState state = ChunkSideState(grid, lo, hi, d);
        if (state == SIDE_COVERED)
        {
            continue;
        }
        for (int j = lo[v]; j < hi[v]; j++)
        {
            for (int i = lo[u]; i < hi[u]; i++)
            {
                int cell[3];
                cell[axis] = side;
                cell[u] = i;
                cell[v] = j;
                if (state == SIDE_PER_CELL)
                {
                    int across[3] = {cell[0], cell[1], cell[2]};
                    across[axis] = beyond;
                    if (MatterGrid_CellAt(grid, across[0], across[1], across[2]))
                    {
                        continue;
                    }
                }
                if (out)
                {
                    out[found] = (MatterFace){cell[0], cell[1], cell[2], (unsigned char)d};
                }
                found++;
            }
        }
    }
    return found;
}

const MatterFace *MatterGrid_Faces(MatterGrid *grid, int *out_count)
{
    if (!grid->faces || grid->faces_revision != grid->revision)
    {
        // Rebuilt: every face of a matter cell whose neighbour is empty or outside. Counted first, so the list is
        // allocated once, at the size it needs.
        static const int step[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        // Visited chunk by chunk (the faces come out in chunk order): an EMPTY chunk has none, a FULL chunk is settled
        // side by side (FullChunkFaces), and a MIXED chunk is checked cell by cell.
        for (int pass = 0; pass < 2; pass++)
        {
            int found = 0;
            for (int c = 0; c < MatterGrid_ChunkCount(grid); c++)
            {
                const MatterChunk *chunk = &grid->chunks[c];
                if (chunk->count == 0)
                {
                    continue;
                }
                const int cx = c % grid->chunks_x;
                const int cy = (c / grid->chunks_x) % grid->chunks_y;
                const int cz = c / (grid->chunks_x * grid->chunks_y);
                int lo[3], hi[3];
                ChunkCells(grid, cx, cy, cz, lo, hi);
                if (!chunk->cells)
                {
                    found = FullChunkFaces(grid, lo, hi, (pass == 1) ? grid->faces : NULL, found);
                    continue;
                }
                for (int z = lo[2]; z < hi[2]; z++)
                {
                    for (int y = lo[1]; y < hi[1]; y++)
                    {
                        for (int x = lo[0]; x < hi[0]; x++)
                        {
                            if (!MatterGrid_CellAt(grid, x, y, z))
                            {
                                continue;
                            }
                            for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                            {
                                if (MatterGrid_IsSolid(grid, x + step[d][0], y + step[d][1], z + step[d][2]))
                                {
                                    continue;
                                }
                                if (pass == 1)
                                {
                                    grid->faces[found] = (MatterFace){x, y, z, (unsigned char)d};
                                }
                                found++;
                            }
                        }
                    }
                }
            }
            if (pass == 0)
            {
                // Size the list for the count (an old, differently sized one is replaced).
                if (grid->faces)
                {
                    Deallocate((void **)&grid->faces, (size_t)grid->face_capacity * sizeof(MatterFace));
                }
                grid->face_capacity = 0;
                grid->face_count = 0;
                if (found == 0)
                {
                    break;
                }
                grid->faces = (MatterFace *)TryAllocateBytes((size_t)found * sizeof(MatterFace));
                if (!grid->faces)
                {
                    break;
                }
                grid->face_capacity = found;
                grid->face_count = found;
            }
        }
        grid->faces_revision = grid->revision;
    }
    *out_count = grid->face_count;
    return grid->faces;
}

//----------------------------------------------------------------------------------
// Quads (greedy meshing per chunk)
//----------------------------------------------------------------------------------
// Append a quad to a chunk's mesh, growing its array (doubling) when full. False when memory runs out.
static bool AddQuad(MatterChunkMesh *mesh, MatterQuad quad)
{
    if (mesh->count == mesh->capacity)
    {
        const int capacity = (mesh->capacity > 0) ? mesh->capacity * 2 : 16;
        MatterQuad *quads = (MatterQuad *)TryAllocateBytes((size_t)capacity * sizeof(MatterQuad));
        if (!quads)
        {
            return false;
        }
        if (mesh->quads)
        {
            MemoryCopy(quads, mesh->quads, (size_t)mesh->count * sizeof(MatterQuad));
            Deallocate((void **)&mesh->quads, (size_t)mesh->capacity * sizeof(MatterQuad));
        }
        mesh->quads = quads;
        mesh->capacity = capacity;
    }
    mesh->quads[mesh->count++] = quad;
    return true;
}

// The index of the lowest set bit of `bits` (not 0). The compiler's instruction where it has one, else a plain scan.
static inline int LowestBit(uint32_t bits)
{
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctz(bits);
#else
    int index = 0;
    while (!(bits & 1u))
    {
        bits >>= 1;
        index++;
    }
    return index;
#endif
}

// BINARY GREEDY MESHING of a MIXED chunk whose matter is all one material (the usual damaged chunk): the same quads, in
// the same order, as MeshChunk's per-cell path, found with bit operations on whole rows instead of a lookup per cell and
// neighbour.
//
// The chunk's cells (and the layer of cells just beyond each side) are held as 16-bit ROWS in three orientations: `along_x`
// [z][y] has bit x set for a cell holding matter, `along_y` [x][z] bit y, `along_z` [y][x] bit z (indices shifted by one
// so -1 and the far side's neighbour fit). For direction d along axis a, the quads' u axis is (a + 1) % 3 and v is
// (a + 2) % 3, so the orientation whose rows run along u is used: in layer L its row v holds the layer's cells, and the
// exposed faces are `row(L) & ~row(L + sign)` (matter here, none beyond). The mask's rows are then covered greedily as
// MeshChunk does: the lowest set face, its run of set bits along u (a count of trailing ones), then down v while the next
// row holds the whole run, clearing it as it goes. Returns -1 when the chunk is not of this kind (several materials),
// else whether every quad fitted in memory.
static int MeshChunkBits(const MatterGrid *grid, const MatterChunk *chunk, const int lo[3], const int hi[3],
                         MatterChunkMesh *mesh)
{
    const int n[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    uint32_t along_x[MATTER_CHUNK_EDGE + 2][MATTER_CHUNK_EDGE + 2] = {{0}};
    uint32_t along_y[MATTER_CHUNK_EDGE + 2][MATTER_CHUNK_EDGE + 2] = {{0}};
    uint32_t along_z[MATTER_CHUNK_EDGE + 2][MATTER_CHUNK_EDGE + 2] = {{0}};
    // The chunk's own cells. Row (y, z) of the chunk is 16 bytes (MatterChunk_Place: x is the byte): a byte that is not
    // 0 holds matter. Every cell of the chunk holding matter must be of one material.
    int material = 0;
    for (int z = 0; z < n[2]; z++)
    {
        for (int y = 0; y < n[1]; y++)
        {
            const uint8_t *cells = &chunk->cells[MatterChunk_Place(0, y, z)];
            if (RowIsEmpty(cells))
            {
                continue;
            }
            uint32_t row = 0;
            for (int x = 0; x < MATTER_CHUNK_EDGE; x++)
            {
                if (!cells[x])
                {
                    continue;
                }
                material = material ? material : (int)cells[x];
                if (x >= n[0] || cells[x] != material)
                {
                    return -1; // Two materials (or matter in bytes past the grid's edge): the per-cell path
                }
                row |= 1u << x;
            }
            along_x[z + 1][y + 1] = row;
            // The same cells in the other two orientations (one entry per cell holding matter).
            for (uint32_t bits = row; bits; bits &= bits - 1u)
            {
                const int x = LowestBit(bits);
                along_y[x + 1][z + 1] |= 1u << y;
                along_z[y + 1][x + 1] |= 1u << z;
            }
        }
    }
    if (material == 0)
    {
        return 1; // No matter (a MIXED chunk always has some; nothing to draw either way)
    }
    // The layer of cells just beyond each side (outside the grid counts as empty), in the orientation that sees it as a
    // neighbouring layer: below and above along z in along_x, along x in along_y, along y in along_z.
    for (int i = 0; i < MATTER_CHUNK_EDGE; i++)
    {
        for (int j = 0; j < MATTER_CHUNK_EDGE; j++)
        {
            // along_x[z][y], bit x, for z = -1 and z = n[2]
            if (i < n[1] && j < n[0])
            {
                along_x[0][i + 1] |= MatterGrid_IsSolid(grid, lo[0] + j, lo[1] + i, lo[2] - 1) ? (1u << j) : 0u;
                along_x[n[2] + 1][i + 1] |= MatterGrid_IsSolid(grid, lo[0] + j, lo[1] + i, hi[2]) ? (1u << j) : 0u;
            }
            // along_y[x][z], bit y, for x = -1 and x = n[0]
            if (i < n[2] && j < n[1])
            {
                along_y[0][i + 1] |= MatterGrid_IsSolid(grid, lo[0] - 1, lo[1] + j, lo[2] + i) ? (1u << j) : 0u;
                along_y[n[0] + 1][i + 1] |= MatterGrid_IsSolid(grid, hi[0], lo[1] + j, lo[2] + i) ? (1u << j) : 0u;
            }
            // along_z[y][x], bit z, for y = -1 and y = n[1]
            if (i < n[0] && j < n[2])
            {
                along_z[0][i + 1] |= MatterGrid_IsSolid(grid, lo[0] + i, lo[1] - 1, lo[2] + j) ? (1u << j) : 0u;
                along_z[n[1] + 1][i + 1] |= MatterGrid_IsSolid(grid, lo[0] + i, hi[1], lo[2] + j) ? (1u << j) : 0u;
            }
        }
    }
    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
    {
        const int axis = d / 2;
        const int sign = (d % 2 == 0) ? 1 : -1;
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        // The orientation whose rows run along u, indexed [layer][row v]: x faces use along_y ([x][z], bits y), y faces
        // along_z ([y][x], bits z), z faces along_x ([z][y], bits x).
        uint32_t(*rows)[MATTER_CHUNK_EDGE + 2] = (axis == 0) ? along_y : ((axis == 1) ? along_z : along_x);
        for (int layer = 0; layer < n[axis]; layer++)
        {
            uint32_t mask[MATTER_CHUNK_EDGE];
            bool any = false;
            for (int j = 0; j < n[v]; j++)
            {
                mask[j] = rows[layer + 1][j + 1] & ~rows[layer + 1 + sign][j + 1];
                any = any || mask[j] != 0u;
            }
            if (!any)
            {
                continue;
            }
            for (int j = 0; j < n[v]; j++)
            {
                while (mask[j])
                {
                    const int i = LowestBit(mask[j]);
                    // The run of set faces from i along u: the trailing ones of the row shifted down to i.
                    const uint32_t from_i = mask[j] >> i;
                    const int width = (from_i == 0xFFFFFFFFu) ? 32 - i : LowestBit(~from_i);
                    const uint32_t run = ((width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u)) << i;
                    mask[j] &= ~run;
                    int height = 1;
                    while (j + height < n[v] && (mask[j + height] & run) == run)
                    {
                        mask[j + height] &= ~run;
                        height++;
                    }
                    int first[3];
                    first[axis] = lo[axis] + layer;
                    first[u] = lo[u] + i;
                    first[v] = lo[v] + j;
                    const MatterQuad quad = {first[0], first[1], first[2], (unsigned char)d, (unsigned char)width,
                                             (unsigned char)height, (unsigned char)material};
                    if (!AddQuad(mesh, quad))
                    {
                        return 0;
                    }
                }
            }
        }
    }
    return 1;
}

// Remesh chunk `c` into `mesh`. For each direction, each layer of the chunk across that direction gets a mask of its
// exposed faces (the cell holds matter, its neighbour that way does not or is outside the grid), which is covered by
// rectangles greedily: from the first set face, grow along u while set, then along v while the whole row is set, clear
// the rectangle and repeat. A FULL chunk only has faces in its outer layer on each side. False when memory runs out.
static bool MeshChunk(const MatterGrid *grid, int c, MatterChunkMesh *mesh)
{
    mesh->count = 0;
    const MatterChunk *chunk = &grid->chunks[c];
    if (chunk->count == 0)
    {
        return true;
    }
    const int cx = c % grid->chunks_x;
    const int cy = (c / grid->chunks_x) % grid->chunks_y;
    const int cz = c / (grid->chunks_x * grid->chunks_y);
    int lo[3], hi[3];
    ChunkCells(grid, cx, cy, cz, lo, hi);
    const bool full = !chunk->cells;
    if (!full)
    {
        // A MIXED chunk of one material (most damaged chunks) is meshed with bit operations on whole rows.
        const int done = MeshChunkBits(grid, chunk, lo, hi, mesh);
        if (done >= 0)
        {
            return done == 1;
        }
    }
    unsigned char mask[MATTER_CHUNK_EDGE][MATTER_CHUNK_EDGE]; // [v][u]: the material of an exposed face not yet in a
                                                              // quad, 0 = none
    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
    {
        const int axis = d / 2;
        const int sign = (d % 2 == 0) ? 1 : -1;
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        const int size_u = hi[u] - lo[u], size_v = hi[v] - lo[v];
        const int outer = (sign > 0) ? hi[axis] - 1 : lo[axis];
        // A FULL chunk's side is settled by what lies beyond it: covered, nothing; exposed, one quad over the whole side;
        // only a MIXED chunk beyond needs the mask.
        const SideState side = full ? ChunkSideState(grid, lo, hi, d) : SIDE_PER_CELL;
        if (side == SIDE_COVERED)
        {
            continue;
        }
        if (side == SIDE_ALL_EXPOSED)
        {
            int first[3] = {lo[0], lo[1], lo[2]};
            first[axis] = outer;
            const MatterQuad quad = {first[0], first[1], first[2], (unsigned char)d, (unsigned char)size_u,
                                     (unsigned char)size_v, chunk->material};
            if (!AddQuad(mesh, quad))
            {
                return false;
            }
            continue;
        }
        for (int layer = lo[axis]; layer < hi[axis]; layer++)
        {
            if (full && layer != outer)
            {
                continue; // Inside a full chunk every neighbour that way is matter
            }
            bool any = false;
            int cell[3];
            cell[axis] = layer;
            for (int j = 0; j < size_v; j++)
            {
                cell[v] = lo[v] + j;
                for (int i = 0; i < size_u; i++)
                {
                    cell[u] = lo[u] + i;
                    int next[3] = {cell[0], cell[1], cell[2]};
                    next[axis] += sign;
                    // The mask holds the exposed face's material (0: no exposed face here).
                    const int material = full ? chunk->material : MatterGrid_MaterialAt(grid, cell[0], cell[1], cell[2]);
                    const bool exposed = material != MATTER_NO_MATERIAL && !MatterGrid_IsSolid(grid, next[0], next[1], next[2]);
                    mask[j][i] = exposed ? (unsigned char)material : 0;
                    any = any || exposed;
                }
            }
            if (!any)
            {
                continue;
            }
            // Cover the mask with rectangles.
            for (int j = 0; j < size_v; j++)
            {
                for (int i = 0; i < size_u; i++)
                {
                    const unsigned char material = mask[j][i];
                    if (!material)
                    {
                        continue;
                    }
                    // Grow over faces of the same material only.
                    int width = 1;
                    while (i + width < size_u && mask[j][i + width] == material)
                    {
                        width++;
                    }
                    int height = 1;
                    for (bool grow = true; grow && j + height < size_v;)
                    {
                        for (int k = 0; k < width && grow; k++)
                        {
                            grow = mask[j + height][i + k] == material;
                        }
                        height += grow ? 1 : 0;
                    }
                    for (int jj = 0; jj < height; jj++)
                    {
                        for (int k = 0; k < width; k++)
                        {
                            mask[j + jj][i + k] = 0;
                        }
                    }
                    int first[3];
                    first[axis] = layer;
                    first[u] = lo[u] + i;
                    first[v] = lo[v] + j;
                    const MatterQuad quad = {first[0], first[1], first[2], (unsigned char)d, (unsigned char)width,
                                             (unsigned char)height, material};
                    if (!AddQuad(mesh, quad))
                    {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

int MatterGrid_UpdateQuads(MatterGrid *grid)
{
    const int chunk_count = MatterGrid_ChunkCount(grid);
    if (!grid->meshes)
    {
        // First use: every chunk starts dirty.
        grid->meshes = (MatterChunkMesh *)TryAllocateBytes((size_t)chunk_count * sizeof(MatterChunkMesh));
        if (!grid->meshes)
        {
            return 0;
        }
        for (int c = 0; c < chunk_count; c++)
        {
            grid->meshes[c].dirty = true;
        }
    }
    int total = 0;
    for (int c = 0; c < chunk_count; c++)
    {
        MatterChunkMesh *mesh = &grid->meshes[c];
        if (mesh->dirty)
        {
            // A chunk that ran out of memory keeps what it managed and stays dirty, so it is tried again.
            mesh->dirty = !MeshChunk(grid, c, mesh);
        }
        total += mesh->count;
    }
    grid->quad_count = total;
    return total;
}

const MatterQuad *MatterGrid_ChunkQuads(const MatterGrid *grid, int chunk, int *out_count)
{
    if (!grid->meshes || chunk < 0 || chunk >= MatterGrid_ChunkCount(grid) || grid->meshes[chunk].count == 0)
    {
        *out_count = 0;
        return NULL;
    }
    *out_count = grid->meshes[chunk].count;
    return grid->meshes[chunk].quads;
}

// Whether every cell just beyond face `direction` (MatterFace order) of the box lo .. hi (inclusive, grid cells) holds
// matter. Beyond the grid's edge there is none, so a face there is open.
// The layer is walked a chunk at a time: an EMPTY chunk under it means open, a UNIFORM one (every cell matter) covers
// its part without looking at cells, and only a MIXED one is checked cell by cell.
static bool FaceCovered(const MatterGrid *grid, const int lo[3], const int hi[3], int direction)
{
    const int axis = direction / 2;
    const int layer = (direction % 2 == 0) ? hi[axis] + 1 : lo[axis] - 1; // +axis faces are even, -axis odd
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    if (layer < 0 || layer >= dims[axis])
    {
        return false;
    }
    int from[3] = {lo[0], lo[1], lo[2]}, to[3] = {hi[0], hi[1], hi[2]};
    from[axis] = to[axis] = layer;
    // Each chunk-sized tile of the layer: [cz0, cz1] x [cy0, cy1] x [cx0, cx1], inclusive.
    for (int cz0 = from[2]; cz0 <= to[2]; cz0 = (cz0 | MATTER_CHUNK_MASK) + 1)
    {
        const int cz1 = ((cz0 | MATTER_CHUNK_MASK) < to[2]) ? (cz0 | MATTER_CHUNK_MASK) : to[2];
        for (int cy0 = from[1]; cy0 <= to[1]; cy0 = (cy0 | MATTER_CHUNK_MASK) + 1)
        {
            const int cy1 = ((cy0 | MATTER_CHUNK_MASK) < to[1]) ? (cy0 | MATTER_CHUNK_MASK) : to[1];
            for (int cx0 = from[0]; cx0 <= to[0]; cx0 = (cx0 | MATTER_CHUNK_MASK) + 1)
            {
                const int cx1 = ((cx0 | MATTER_CHUNK_MASK) < to[0]) ? (cx0 | MATTER_CHUNK_MASK) : to[0];
                const MatterChunk *chunk = MatterGrid_ChunkOf(grid, cx0, cy0, cz0);
                if (chunk->count == 0)
                {
                    return false; // EMPTY
                }
                if (!chunk->cells)
                {
                    continue; // UNIFORM: all matter
                }
                for (int z = cz0; z <= cz1; z++)
                {
                    for (int y = cy0; y <= cy1; y++)
                    {
                        for (int x = cx0; x <= cx1; x++)
                        {
                            if (!chunk->cells[MatterChunk_Place(x, y, z)])
                            {
                                return false;
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

// Rebuild the collision boxes of chunk `chunk` into `entry`: the chunk's cells copied to a byte per cell, then covered
// greedily (the first cell not yet boxed, grown along x, then y, then z while every cell taken in is matter not yet
// boxed), each box's faces then checked against the cells beyond them. False when memory runs out (the boxes made so
// far are kept, and the chunk stays dirty).
static bool BoxChunk(const MatterGrid *grid, int chunk, MatterChunkBoxes *entry)
{
    entry->count = 0;
    const MatterChunk *record = &grid->chunks[chunk];
    if (record->count == 0)
    {
        return true; // EMPTY: no boxes
    }
    int first[3];
    MatterGrid_ChunkFirstCell(grid, chunk, first);
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int size[3];
    for (int a = 0; a < 3; a++)
    {
        size[a] = (first[a] + MATTER_CHUNK_EDGE < dims[a]) ? MATTER_CHUNK_EDGE : dims[a] - first[a];
    }
    // The chunk's cells, one byte each (x fastest inside the chunk), cleared as they are boxed: a UNIFORM chunk is all
    // matter, a MIXED one is read from its own cell bytes.
    unsigned char left[MATTER_CHUNK_CELLS];
    if (!record->cells)
    {
        memset(left, 1, (size_t)size[0] * (size_t)size[1] * (size_t)size[2]);
    }
    else
    {
        for (int z = 0; z < size[2]; z++)
        {
            for (int y = 0; y < size[1]; y++)
            {
                for (int x = 0; x < size[0]; x++)
                {
                    left[(((z * size[1]) + y) * size[0]) + x] = record->cells[MatterChunk_Place(x, y, z)] != 0;
                }
            }
        }
    }
#define LEFT(x, y, z) left[((((z) * size[1]) + (y)) * size[0]) + (x)]
    for (int z = 0; z < size[2]; z++)
    {
        for (int y = 0; y < size[1]; y++)
        {
            for (int x = 0; x < size[0]; x++)
            {
                if (!LEFT(x, y, z))
                {
                    continue;
                }
                // Grow along x (a run), then y (whole runs), then z (whole layers of that rectangle).
                int hi[3] = {x, y, z};
                while (hi[0] + 1 < size[0] && LEFT(hi[0] + 1, y, z))
                {
                    hi[0]++;
                }
                for (bool grows = true; grows && hi[1] + 1 < size[1];)
                {
                    for (int i = x; i <= hi[0] && grows; i++)
                    {
                        grows = LEFT(i, hi[1] + 1, z) != 0;
                    }
                    hi[1] += grows ? 1 : 0;
                }
                for (bool grows = true; grows && hi[2] + 1 < size[2];)
                {
                    for (int j = y; j <= hi[1] && grows; j++)
                    {
                        for (int i = x; i <= hi[0] && grows; i++)
                        {
                            grows = LEFT(i, j, hi[2] + 1) != 0;
                        }
                    }
                    hi[2] += grows ? 1 : 0;
                }
                for (int k = z; k <= hi[2]; k++)
                {
                    for (int j = y; j <= hi[1]; j++)
                    {
                        for (int i = x; i <= hi[0]; i++)
                        {
                            LEFT(i, j, k) = 0;
                        }
                    }
                }
                // Store it, growing the list by doubling.
                if (entry->count == entry->capacity)
                {
                    const int grown = (entry->capacity > 0) ? entry->capacity * 2 : 8;
                    MatterCellBox *boxes = (MatterCellBox *)TryAllocateBytes((size_t)grown * sizeof(MatterCellBox));
                    if (!boxes)
                    {
                        return false;
                    }
                    if (entry->boxes)
                    {
                        MemoryCopy(boxes, entry->boxes, (size_t)entry->count * sizeof(MatterCellBox));
                        Deallocate((void **)&entry->boxes, (size_t)entry->capacity * sizeof(MatterCellBox));
                    }
                    entry->boxes = boxes;
                    entry->capacity = grown;
                }
                MatterCellBox *box = &entry->boxes[entry->count++];
                *box = (MatterCellBox){.lo = {(uint8_t)x, (uint8_t)y, (uint8_t)z},
                                       .hi = {(uint8_t)hi[0], (uint8_t)hi[1], (uint8_t)hi[2]}};
                const int glo[3] = {first[0] + x, first[1] + y, first[2] + z};
                const int ghi[3] = {first[0] + hi[0], first[1] + hi[1], first[2] + hi[2]};
                for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                {
                    box->closed |= FaceCovered(grid, glo, ghi, d) ? (uint8_t)(1u << d) : 0u;
                }
            }
        }
    }
#undef LEFT
    return true;
}

const MatterCellBox *MatterGrid_ChunkBoxes(MatterGrid *grid, int chunk, int *out_count)
{
    *out_count = 0;
    const int chunk_count = MatterGrid_ChunkCount(grid);
    if (chunk < 0 || chunk >= chunk_count || grid->chunks[chunk].count == 0)
    {
        return NULL;
    }
    if (!grid->collision)
    {
        // First use: every chunk starts dirty.
        grid->collision = (MatterChunkBoxes *)TryAllocateBytes((size_t)chunk_count * sizeof(MatterChunkBoxes));
        if (!grid->collision)
        {
            return NULL;
        }
        for (int c = 0; c < chunk_count; c++)
        {
            grid->collision[c].dirty = true;
        }
    }
    MatterChunkBoxes *entry = &grid->collision[chunk];
    if (entry->dirty)
    {
        entry->dirty = !BoxChunk(grid, chunk, entry);
    }
    *out_count = entry->count;
    return entry->count > 0 ? entry->boxes : NULL;
}

bool MatterGrid_WantsCollect(void)
{
    // Worth it once the store has grown well past what was held after the last collection (splits and resamples leave
    // grids behind only when a caller does not release them).
    return s_live > (s_live_after_collect * 2) + 16;
}

void MatterGrid_BeginCollect(void)
{
    for (int slot = 0; slot < s_slots; slot++)
    {
        if (s_grids[slot])
        {
            s_grids[slot]->marked = false;
        }
    }
}

void MatterGrid_Mark(MatterGridId id)
{
    MatterGrid *grid = MatterGrid_Get(id);
    if (grid)
    {
        grid->marked = true;
    }
}

void MatterGrid_EndCollect(void)
{
    for (int slot = 0; slot < s_slots; slot++)
    {
        if (s_grids[slot] && !s_grids[slot]->marked)
        {
            FreeGrid(&s_grids[slot]);
            s_live--;
        }
    }
    while (s_slots > 0 && !s_grids[s_slots - 1])
    {
        s_slots--;
    }
    s_live_after_collect = s_live;
}

void MatterGrid_Shutdown(void)
{
    for (int slot = 0; slot < s_slots; slot++)
    {
        if (s_grids[slot])
        {
            FreeGrid(&s_grids[slot]);
        }
    }
    if (s_grids)
    {
        Deallocate((void **)&s_grids, (size_t)s_capacity * sizeof(MatterGrid *));
    }
    s_slots = 0;
    s_capacity = 0;
    s_live = 0;
    s_live_after_collect = 0;
}

//----------------------------------------------------------------------------------
// Self-check
//----------------------------------------------------------------------------------
// A new grid for the self-check with the cells for which `fill(x, y, z)` is true.
static MatterGrid *VerifyGrid(int dx, int dy, int dz, float size, bool (*fill)(int, int, int), MatterGridId *out_id)
{
    *out_id = MatterGrid_Create(dx, dy, dz, size, ZERO_VECTOR_3D);
    MatterGrid *grid = MatterGrid_Get(*out_id);
    for (int z = 0; grid && z < dz; z++)
    {
        for (int y = 0; y < dy; y++)
        {
            for (int x = 0; x < dx; x++)
            {
                if (fill(x, y, z))
                {
                    MatterGrid_Set(grid, x, y, z, true);
                }
            }
        }
    }
    return grid;
}
static bool FillAll(int x, int y, int z) { (void)x; (void)y; (void)z; return true; }
static bool FillGapped(int x, int y, int z) { (void)y; (void)z; return x != 2; }       // Two islands along x
static bool FillChecker(int x, int y, int z) { return ((x + y + z) & 1) == 0; }         // Ragged: many boxes
static bool FillHalfCoarse(int x, int y, int z) { (void)y; (void)z; return x == 0; }   // Half of one coarse cell
static bool FillLowerHalf(int x, int y, int z) { (void)x; (void)y; return z < 2; }     // The lower half of a cube
static bool FillThreeEighths(int x, int y, int z) { return z == 0 && x + y <= 1; }
// A 16 x 16 slab with a square hole of cells 4 .. 11 along x and y.
static bool FillSquareHole(int x, int y, int z)
{
    (void)z;
    return !(x >= 4 && x <= 11 && y >= 4 && y <= 11);
}
// A 16 x 16 slab with a round hole of radius 5 cells through its middle: its stepped rim needs too many boxes as it is.
static bool FillRoundHole(int x, int y, int z)
{
    (void)z;
    const float dx = (float)x - 7.5f, dy = (float)y - 7.5f;
    return (dx * dx) + (dy * dy) >= 25.0f;
}      // 3 of 8 cells

bool MatterGrid_Verify(void)
{
    int failures = 0;
    MatterGridId id_a, id_b;

    // Island labelling: a row of five with the middle cell empty is two islands.
    MatterGrid *row = VerifyGrid(5, 1, 1, 0.1f, FillGapped, &id_a);
    int labels[5];
    failures += (!row || MatterGrid_LabelIslands(row, labels) != 2 || labels[0] != labels[1] || labels[1] == labels[3]);
    const MatterGridId extracted = row ? MatterGrid_Extract(row, labels, labels[3]) : MATTER_NO_GRID;
    const MatterGrid *right = MatterGrid_Get(extracted);
    failures += (!right || right->solid_count != 2 || fabsf(right->origin.x - 0.3f) > 1e-5f);
    MatterGrid_Release(extracted);
    MatterGrid_Release(id_a);

    // Chunks: a full 33 x 17 x 5 block spans 3 x 2 x 1 chunks (the far ones partly outside the grid), all FULL, so it
    // keeps no bits; its faces are only the outer ones. Emptying a cell makes its chunk MIXED (bits), refilling it makes
    // it FULL again (bits freed), and the cell reads back right across a chunk border.
    MatterGrid *chunked = VerifyGrid(33, 17, 5, 0.1f, FillAll, &id_a);
    const size_t records = chunked ? (size_t)MatterGrid_ChunkCount(chunked) * sizeof(MatterChunk) : 0;
    int chunked_faces = 0;
    failures += (!chunked || MatterGrid_ChunkCount(chunked) != 6 || MatterGrid_StorageBytes(chunked) != records ||
                 !MatterGrid_Faces(chunked, &chunked_faces) || chunked_faces != 2 * ((33 * 17) + (33 * 5) + (17 * 5)));
    if (chunked)
    {
        MatterGrid_Set(chunked, 16, 16, 2, false);
        failures += (MatterGrid_StorageBytes(chunked) == records || MatterGrid_IsSolid(chunked, 16, 16, 2) ||
                     !MatterGrid_IsSolid(chunked, 15, 16, 2) || !MatterGrid_IsSolid(chunked, 16, 15, 2) ||
                     chunked->solid_count != (33 * 17 * 5) - 1);
        MatterGrid_Set(chunked, 16, 16, 2, true);
        failures += (MatterGrid_StorageBytes(chunked) != records || !MatterGrid_IsSolid(chunked, 16, 16, 2));
        // Quads: one per chunk side on the block's surface (12 on +-z, 4 on +-x, 6 on +-y), covering exactly the
        // exposed faces; emptying and refilling a cell remeshes back to the same.
        int quads_before = MatterGrid_UpdateQuads(chunked);
        int area = 0;
        for (int c = 0; c < MatterGrid_ChunkCount(chunked); c++)
        {
            int count = 0;
            const MatterQuad *quads = MatterGrid_ChunkQuads(chunked, c, &count);
            for (int q = 0; q < count; q++)
            {
                area += quads[q].size_u * quads[q].size_v;
            }
        }
        failures += (quads_before != 22 || area != chunked_faces);
        MatterGrid_Set(chunked, 0, 0, 0, false);
        failures += (MatterGrid_UpdateQuads(chunked) == quads_before);
        MatterGrid_Set(chunked, 0, 0, 0, true);
        failures += (MatterGrid_UpdateQuads(chunked) != quads_before);
    }
    MatterGrid_Release(id_a);

    // Materials: a 20 x 1 x 1 row of material 2 is two UNIFORM chunks (no cell bytes). A different material in one cell
    // makes its chunk MIXED and reads back beside its neighbours; restoring it makes the chunk UNIFORM again. Refilling
    // an emptied cell gives material 1.
    MatterGrid *row_m = VerifyGrid(20, 1, 1, 0.1f, FillAll, &id_a);
    if (row_m)
    {
        for (int x = 0; x < 20; x++)
        {
            MatterGrid_SetMaterial(row_m, x, 0, 0, 2);
        }
        const size_t row_records = (size_t)MatterGrid_ChunkCount(row_m) * sizeof(MatterChunk);
        failures += (MatterGrid_StorageBytes(row_m) != row_records || MatterGrid_MaterialAt(row_m, 17, 0, 0) != 2);
        MatterGrid_SetMaterial(row_m, 3, 0, 0, 5);
        failures += (MatterGrid_StorageBytes(row_m) == row_records || MatterGrid_MaterialAt(row_m, 3, 0, 0) != 5 ||
                     MatterGrid_MaterialAt(row_m, 4, 0, 0) != 2 || row_m->solid_count != 20);
        MatterGrid_SetMaterial(row_m, 3, 0, 0, 2);
        failures += (MatterGrid_StorageBytes(row_m) != row_records);
        MatterGrid_Set(row_m, 4, 0, 0, false);
        MatterGrid_Set(row_m, 4, 0, 0, true);
        failures += (MatterGrid_MaterialAt(row_m, 4, 0, 0) != 1 || row_m->solid_count != 20);
    }
    failures += !row_m;
    MatterGrid_Release(id_a);
    // Coarsening keeps the majority material: 4 x 2 x 2 cells of materials 3, 3, 4, 4 along x become 3, 4.
    MatterGrid *pair_m = VerifyGrid(4, 2, 2, 0.1f, FillAll, &id_a);
    for (int z = 0; pair_m && z < 2; z++)
    {
        for (int y = 0; y < 2; y++)
        {
            for (int x = 0; x < 4; x++)
            {
                MatterGrid_SetMaterial(pair_m, x, y, z, (x < 2) ? 3 : 4);
            }
        }
    }
    const MatterGridId coarse_m_id = pair_m ? MatterGrid_Resample(pair_m, 0.2f) : MATTER_NO_GRID;
    const MatterGrid *coarse_m = MatterGrid_Get(coarse_m_id);
    failures += (!coarse_m || coarse_m->dim_x != 2 || MatterGrid_MaterialAt(coarse_m, 0, 0, 0) != 3 ||
                 MatterGrid_MaterialAt(coarse_m, 1, 0, 0) != 4);
    MatterGrid_Release(coarse_m_id);
    MatterGrid_Release(id_a);

    // Resampling finer by a whole ratio is exact: each cell splits into 2 x 2 x 2.
    MatterGrid *plate = VerifyGrid(2, 1, 1, 0.2f, FillAll, &id_a);
    MatterGridId finer_id = plate ? MatterGrid_Resample(plate, 0.1f) : MATTER_NO_GRID;
    MatterGrid *finer = MatterGrid_Get(finer_id);
    failures += (!finer || finer->solid_count != 16 || finer->dim_x != 4 || finer->dim_y != 2 || finer->dim_z != 2);
    MatterGrid_Release(finer_id);
    MatterGrid_Release(id_a);

    // Coarser: the lower half of a cube is whole coarse cells (4 of 8); half a coarse cell is kept (half volume, a
    // half); less than half is dropped.
    MatterGrid *cube = VerifyGrid(4, 4, 4, 0.1f, FillLowerHalf, &id_a);
    MatterGridId coarser_id = cube ? MatterGrid_Resample(cube, 0.2f) : MATTER_NO_GRID;
    MatterGrid *coarser = MatterGrid_Get(coarser_id);
    failures += (!coarser || coarser->solid_count != 4 || coarser->dim_z != 1);
    MatterGrid_Release(coarser_id);
    MatterGrid_Release(id_a);
    MatterGrid *half = VerifyGrid(2, 2, 2, 0.1f, FillHalfCoarse, &id_a);
    MatterGridId half_id = half ? MatterGrid_Resample(half, 0.2f) : MATTER_NO_GRID;
    failures += (!MatterGrid_Get(half_id) || MatterGrid_Get(half_id)->solid_count != 1);
    MatterGrid_Release(half_id);
    MatterGrid_Release(id_a);
    MatterGrid *less = VerifyGrid(2, 2, 2, 0.1f, FillThreeEighths, &id_a); // Cells (0,0,0), (1,0,0), (0,1,0)
    failures += (!less || MatterGrid_Resample(less, 0.2f) != MATTER_NO_GRID || less->solid_count != 3);
    MatterGrid_Release(id_a);

    // Coarser by a ratio that is not whole is centred: a full 0.4 cube in 0.25 cells is 2 x 2 x 2 cells overshooting
    // by 0.1, split 0.05 to each end, so every coarse cell is 0.8^3 = 51 % matter and all 8 are kept (anchored at the
    // corner, the far cells would hold 0.6 of a cell per axis and only 1 would be kept). The origin moves back 0.05.
    MatterGrid *solid = VerifyGrid(4, 4, 4, 0.1f, FillAll, &id_a);
    MatterGridId centred_id = solid ? MatterGrid_Resample(solid, 0.25f) : MATTER_NO_GRID;
    const MatterGrid *centred = MatterGrid_Get(centred_id);
    failures += (!centred || centred->solid_count != 8 || fabsf(centred->origin.x - (solid->origin.x - 0.05f)) > 1e-5f);
    MatterGrid_Release(centred_id);
    MatterGrid_Release(id_a);

    // A full box is one box piece of the right size; the exposed faces of a 2 x 1 x 1 block are its 10 outer faces.
    MatterGrid *block = VerifyGrid(3, 2, 2, 0.1f, FillAll, &id_a);
    Body3dPiece pieces[BODY3D_MAX_PIECES];
    failures += (!block || MatterGrid_BakePieces(block, pieces) != 1 || pieces[0].shape != BODY3D_SHAPE_BOX ||
                 fabsf(pieces[0].half_extents.x - 0.15f) > 1e-5f || fabsf(pieces[0].offset.x - 0.15f) > 1e-5f);
    // Its collision boxes: one chunk, one box, no face closed (every face is on the grid's edge).
    int block_boxes = 0;
    const MatterCellBox *block_box = block ? MatterGrid_ChunkBoxes(block, 0, &block_boxes) : NULL;
    failures += (block_boxes != 1 || !block_box || block_box->hi[0] != 2 || block_box->closed != 0);
    MatterGrid *pair = VerifyGrid(2, 1, 1, 0.1f, FillAll, &id_b);
    int face_count = 0;
    failures += (!pair || MatterGrid_Faces(pair, &face_count) == NULL || face_count != 10);
    MatterGrid_Release(id_b);
    MatterGrid_Release(id_a);

    // A ragged shape (a 6 x 6 x 6 checkerboard) needs 108 boxes, more than BODY3D_MAX_PIECES, so it bakes to one convex
    // piece (as every matter body's own piece is).
    MatterGrid *ragged = VerifyGrid(6, 6, 6, 0.1f, FillChecker, &id_a);
    failures += (!ragged || MatterGrid_BakePieces(ragged, pieces) != 1 || pieces[0].shape != BODY3D_SHAPE_CONVEX);
    failures += (!ragged || !MatterGrid_HullPiece(ragged, &pieces[0]) || pieces[0].shape != BODY3D_SHAPE_CONVEX);
    MatterGrid_Release(id_a);

    // Collision boxes across chunks: a full 20 x 1 x 1 row is two chunks' boxes (16 cells, then 4), the faces where they
    // meet closed (matter beyond them) and the rest open. Emptying cell 17 splits the second chunk's matter into two
    // boxes and leaves the first chunk alone (its +x face still closed by cell 16); emptying cell 16, just across the
    // first chunk's side, boxes the first chunk again with that face open.
    MatterGrid *strip = VerifyGrid(20, 1, 1, 0.1f, FillAll, &id_a);
    int first_count = 0, second_count = 0;
    const MatterCellBox *first_boxes = strip ? MatterGrid_ChunkBoxes(strip, 0, &first_count) : NULL;
    const MatterCellBox *second_boxes = strip ? MatterGrid_ChunkBoxes(strip, 1, &second_count) : NULL;
    failures += (first_count != 1 || second_count != 1 || !first_boxes || !second_boxes ||
                 first_boxes[0].hi[0] != 15 || first_boxes[0].closed != 1u || second_boxes[0].hi[0] != 3 ||
                 second_boxes[0].closed != 2u);
    if (strip)
    {
        MatterGrid_Set(strip, 17, 0, 0, false);
        second_boxes = MatterGrid_ChunkBoxes(strip, 1, &second_count);
        first_boxes = MatterGrid_ChunkBoxes(strip, 0, &first_count);
        failures += (second_count != 2 || first_count != 1 || first_boxes[0].closed != 1u);
        MatterGrid_Set(strip, 16, 0, 0, false); // Cell 16 is across chunk 0's +x side: chunk 0 is boxed again, face open
        first_boxes = MatterGrid_ChunkBoxes(strip, 0, &first_count);
        failures += (first_count != 1 || first_boxes[0].closed != 0u);
    }
    MatterGrid_Release(id_a);

    // A slab with a round hole needs more than BODY3D_MAX_PIECES boxes (its stepped rim), so it bakes to the hull; a
    // slab with a square hole is exactly 4 boxes round it (the strips below, the two sides, the strip above).
    MatterGrid *holed = VerifyGrid(16, 16, 2, 0.1f, FillRoundHole, &id_a);
    MatterBox holed_boxes[BODY3D_MAX_PIECES];
    failures += (!holed || MatterGrid_FitBoxes(holed, holed_boxes, BODY3D_MAX_PIECES) != 0 ||
                 MatterGrid_BakePieces(holed, pieces) != 1 || pieces[0].shape != BODY3D_SHAPE_CONVEX);
    MatterGrid_Release(id_a);
    MatterGrid *framed = VerifyGrid(16, 16, 2, 0.1f, FillSquareHole, &id_a);
    failures += (!framed || MatterGrid_FitBoxes(framed, holed_boxes, BODY3D_MAX_PIECES) != 4);
    MatterGrid_Release(id_a);

    LOG_INFO("MATTER GRID: %d self-check(s) failed (islands, resample finer and coarser, pieces, faces)\n", failures);
    return failures == 0;
}
