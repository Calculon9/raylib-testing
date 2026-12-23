/**********************************************************************************************
*
MATTER GRID MODULE (implementation)
*
**********************************************************************************************/
#include "physics/matter_grid.h"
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

// Free a grid's memory (its cells, its face cache and itself); *grid is set to NULL.
static void FreeGrid(MatterGrid **grid)
{
    MatterGrid *g = *grid;
    if (g->cells)
    {
        Deallocate((void **)&g->cells, (size_t)MatterGrid_CellCount(g));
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
    // The product is taken in 64 bits so a huge box is refused rather than wrapping round.
    if (!CellSizeIsValid(cell_size) || dim_x < 1 || dim_y < 1 || dim_z < 1 || !OriginIsFinite(origin) ||
        (long long)dim_x * dim_y * dim_z > MATTER_MAX_CELLS)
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
    grid->cells = (unsigned char *)TryAllocateBytes((size_t)dim_x * dim_y * dim_z);
    if (!grid->cells)
    {
        Deallocate((void **)&grid, sizeof(MatterGrid));
        return MATTER_NO_GRID;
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

bool MatterGrid_IsSolid(const MatterGrid *grid, int x, int y, int z)
{
    if (x < 0 || y < 0 || z < 0 || x >= grid->dim_x || y >= grid->dim_y || z >= grid->dim_z)
    {
        return false;
    }
    return grid->cells[MatterGrid_Index(grid, x, y, z)] != 0;
}

bool MatterGrid_Set(MatterGrid *grid, int x, int y, int z, bool solid)
{
    if (x < 0 || y < 0 || z < 0 || x >= grid->dim_x || y >= grid->dim_y || z >= grid->dim_z)
    {
        return false;
    }
    unsigned char *cell = &grid->cells[MatterGrid_Index(grid, x, y, z)];
    if ((*cell != 0) != solid)
    {
        *cell = solid ? 1 : 0;
        grid->solid_count += solid ? 1 : -1;
        grid->revision++;
    }
    return true;
}

// The smallest box (cell indices, inclusive) holding every cell for which `keep` is true; false when there is none.
// With labels == NULL a cell is kept when it holds matter, otherwise when its label equals `label`.
static bool CellBounds(const MatterGrid *grid, const int *labels, int label, int low[3], int high[3])
{
    low[0] = grid->dim_x; low[1] = grid->dim_y; low[2] = grid->dim_z;
    high[0] = high[1] = high[2] = -1;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                const int index = MatterGrid_Index(grid, x, y, z);
                const bool keep = labels ? (labels[index] == label) : (grid->cells[index] != 0);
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
                const int index = MatterGrid_Index(grid, x, y, z);
                if (labels ? (labels[index] == label) : (grid->cells[index] != 0))
                {
                    MatterGrid_Set(copy, x - low[0], y - low[1], z - low[2], true);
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
    Deallocate((void **)&grid->cells, (size_t)MatterGrid_CellCount(grid));
    grid->cells = copy->cells;
    grid->dim_x = copy->dim_x;
    grid->dim_y = copy->dim_y;
    grid->dim_z = copy->dim_z;
    grid->origin = copy->origin;
    grid->revision++;
    copy->cells = NULL; // Handed over: the copy is freed without them
    MatterGrid_Release(copy_id);
    return true;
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
    // Flood fill (breadth first) from each matter cell not yet labelled, across the six face neighbours.
    static const int step[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    int islands = 0;
    for (int seed = 0; seed < count; seed++)
    {
        if (!grid->cells[seed] || labels[seed])
        {
            continue;
        }
        islands++;
        int head = 0, tail = 0;
        queue[tail++] = seed;
        labels[seed] = islands;
        while (head < tail)
        {
            const int index = queue[head++];
            const int x = index % grid->dim_x;
            const int y = (index / grid->dim_x) % grid->dim_y;
            const int z = index / (grid->dim_x * grid->dim_y);
            for (int s = 0; s < 6; s++)
            {
                const int nx = x + step[s][0], ny = y + step[s][1], nz = z + step[s][2];
                if (!MatterGrid_IsSolid(grid, nx, ny, nz))
                {
                    continue;
                }
                const int next = MatterGrid_Index(grid, nx, ny, nz);
                if (!labels[next])
                {
                    labels[next] = islands;
                    queue[tail++] = next;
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
                // The volume of old matter inside it: each old cell's overlap along x, y and z multiplied.
                float covered = 0.0f;
                for (int oz = first[2]; oz <= last[2]; oz++)
                {
                    const float dz = Overlap(lo[2], lo[2] + new_size, oz, old_size);
                    for (int oy = first[1]; oy <= last[1]; oy++)
                    {
                        const float dy = Overlap(lo[1], lo[1] + new_size, oy, old_size);
                        for (int ox = first[0]; ox <= last[0]; ox++)
                        {
                            if (grid->cells[MatterGrid_Index(grid, ox, oy, oz)])
                            {
                                covered += Overlap(lo[0], lo[0] + new_size, ox, old_size) * dy * dz;
                            }
                        }
                    }
                }
                if (covered / new_volume >= MATTER_HALF_VOLUME)
                {
                    MatterGrid_Set(out, nx, ny, nz, true);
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

// Greedy boxes over the matter: the next box starts at the first cell not yet boxed (x fastest, then y, then z) and
// grows along x, then y, then z while every cell it would take in is matter not yet boxed. Boxes are written to
// out_pieces; returns how many boxes the matter needs, counting past `capacity` (nothing is written beyond it).
static int GreedyBoxes(const MatterGrid *grid, unsigned char *remaining, Body3dPiece *out_pieces, int capacity)
{
    int boxes = 0;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                if (!remaining[MatterGrid_Index(grid, x, y, z)])
                {
                    continue;
                }
                // Grow along x, then y (a whole row of that length), then z (a whole slab of that size).
                int x1 = x;
                while (x1 + 1 < grid->dim_x && remaining[MatterGrid_Index(grid, x1 + 1, y, z)])
                {
                    x1++;
                }
                int y1 = y;
                for (bool grow = true; grow && y1 + 1 < grid->dim_y;)
                {
                    for (int i = x; i <= x1 && grow; i++)
                    {
                        grow = remaining[MatterGrid_Index(grid, i, y1 + 1, z)] != 0;
                    }
                    y1 += grow ? 1 : 0;
                }
                int z1 = z;
                for (bool grow = true; grow && z1 + 1 < grid->dim_z;)
                {
                    for (int j = y; j <= y1 && grow; j++)
                    {
                        for (int i = x; i <= x1 && grow; i++)
                        {
                            grow = remaining[MatterGrid_Index(grid, i, j, z1 + 1)] != 0;
                        }
                    }
                    z1 += grow ? 1 : 0;
                }
                // Take the box's cells out of the matter still to be boxed.
                for (int k = z; k <= z1; k++)
                {
                    for (int j = y; j <= y1; j++)
                    {
                        for (int i = x; i <= x1; i++)
                        {
                            remaining[MatterGrid_Index(grid, i, j, k)] = 0;
                        }
                    }
                }
                if (boxes < capacity)
                {
                    // The box's centre and half size in the body's axes.
                    const float s = grid->cell_size;
                    out_pieces[boxes] = (Body3dPiece){
                        .shape = BODY3D_SHAPE_BOX,
                        .half_extents = {0.5f * s * (float)(x1 - x + 1), 0.5f * s * (float)(y1 - y + 1),
                                         0.5f * s * (float)(z1 - z + 1)},
                        .offset = {grid->origin.x + s * 0.5f * (float)(x + x1 + 1),
                                   grid->origin.y + s * 0.5f * (float)(y + y1 + 1),
                                   grid->origin.z + s * 0.5f * (float)(z + z1 + 1)},
                        .orientation = IDENTITY_QUATERNION};
                }
                boxes++;
            }
        }
    }
    return boxes;
}

// The one convex piece for matter too ragged for BODY3D_MAX_PIECES boxes: the hull of the matter's extreme cell corners
// in 14 directions (the six axes, the eight diagonals), written to *out_piece. False when the corners span no volume
// or the solid store is out of memory.
static bool HullPiece(const MatterGrid *grid, Body3dPiece *out_piece)
{
    static const float directions[14][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},
                                            {0, 0, -1}, {1, 1, 1},   {1, 1, -1}, {1, -1, 1}, {1, -1, -1},
                                            {-1, 1, 1}, {-1, 1, -1}, {-1, -1, 1}, {-1, -1, -1}};
    float best[14];
    Vector3d point[14];
    for (int d = 0; d < 14; d++)
    {
        best[d] = -INFINITY;
    }
    const float s = grid->cell_size;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                if (!grid->cells[MatterGrid_Index(grid, x, y, z)])
                {
                    continue;
                }
                // For each direction the cell's furthest corner is the one on the positive side of each axis the
                // direction points along (a direction of 0 on an axis takes the near side).
                for (int d = 0; d < 14; d++)
                {
                    const Vector3d corner = {grid->origin.x + s * (float)(x + (directions[d][0] > 0.0f ? 1 : 0)),
                                             grid->origin.y + s * (float)(y + (directions[d][1] > 0.0f ? 1 : 0)),
                                             grid->origin.z + s * (float)(z + (directions[d][2] > 0.0f ? 1 : 0))};
                    const float along = corner.x * directions[d][0] + corner.y * directions[d][1] +
                                        corner.z * directions[d][2];
                    if (along > best[d])
                    {
                        best[d] = along;
                        point[d] = corner;
                    }
                }
            }
        }
    }
    const Body3dConvexId solid = Body3dConvex_FromPoints(point, 14); // Duplicate corners are merged by the store
    if (solid == BODY3D_NO_CONVEX)
    {
        return false;
    }
    // The corners are in the body's axes, so the piece sits at the origin; Body3d_Make centres it on its own centre.
    *out_piece = (Body3dPiece){.shape = BODY3D_SHAPE_CONVEX, .convex = solid, .orientation = IDENTITY_QUATERNION};
    return true;
}

int MatterGrid_BuildPieces(const MatterGrid *grid, Body3dPiece out_pieces[BODY3D_MAX_PIECES], bool *out_is_hull)
{
    if (out_is_hull)
    {
        *out_is_hull = false;
    }
    if (grid->solid_count <= 0)
    {
        return 0;
    }
    // The boxes are cut from a copy of the cells, which the cutting empties.
    const int count = MatterGrid_CellCount(grid);
    unsigned char *remaining = (unsigned char *)TryAllocateBytes((size_t)count);
    if (!remaining)
    {
        return 0;
    }
    MemoryCopy(remaining, grid->cells, (size_t)count);
    const int boxes = GreedyBoxes(grid, remaining, out_pieces, BODY3D_MAX_PIECES);
    Deallocate((void **)&remaining, (size_t)count);
    if (boxes <= BODY3D_MAX_PIECES)
    {
        return boxes;
    }
    // Too ragged for boxes: one convex piece.
    if (!HullPiece(grid, &out_pieces[0]))
    {
        return 0;
    }
    if (out_is_hull)
    {
        *out_is_hull = true;
    }
    return 1;
}

const MatterFace *MatterGrid_Faces(MatterGrid *grid, int *out_count)
{
    if (!grid->faces || grid->faces_revision != grid->revision)
    {
        // Rebuilt: every face of a matter cell whose neighbour is empty or outside. Counted first, so the list is
        // allocated once, at the size it needs.
        static const int step[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (int pass = 0; pass < 2; pass++)
        {
            int found = 0;
            for (int z = 0; z < grid->dim_z; z++)
            {
                for (int y = 0; y < grid->dim_y; y++)
                {
                    for (int x = 0; x < grid->dim_x; x++)
                    {
                        if (!grid->cells[MatterGrid_Index(grid, x, y, z)])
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

int MatterGrid_Count(void)
{
    return s_live;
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
static bool FillThreeEighths(int x, int y, int z) { return z == 0 && x + y <= 1; }      // 3 of 8 cells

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
    bool is_hull = true;
    failures += (!block || MatterGrid_BuildPieces(block, pieces, &is_hull) != 1 || is_hull ||
                 pieces[0].shape != BODY3D_SHAPE_BOX || fabsf(pieces[0].half_extents.x - 0.15f) > 1e-5f ||
                 fabsf(pieces[0].offset.x - 0.15f) > 1e-5f);
    MatterGrid *pair = VerifyGrid(2, 1, 1, 0.1f, FillAll, &id_b);
    int face_count = 0;
    failures += (!pair || MatterGrid_Faces(pair, &face_count) == NULL || face_count != 10);
    MatterGrid_Release(id_b);
    MatterGrid_Release(id_a);

    // A ragged shape (a 4 x 4 x 4 checkerboard) needs more than 8 boxes, so it becomes one convex piece.
    MatterGrid *ragged = VerifyGrid(4, 4, 4, 0.1f, FillChecker, &id_a);
    failures += (!ragged || MatterGrid_BuildPieces(ragged, pieces, &is_hull) != 1 || !is_hull ||
                 pieces[0].shape != BODY3D_SHAPE_CONVEX);
    MatterGrid_Release(id_a);

    LOG_INFO("MATTER GRID: %d self-check(s) failed (islands, resample finer and coarser, pieces, faces)\n", failures);
    return failures == 0;
}
