/**********************************************************************************************
*
MATTER BREAK MODULE (implementation)
*
The rules moved here from the 3D matter body module unchanged, so a 3D body breaks exactly as before.
*
**********************************************************************************************/
#include "world/matter_break.h"

#include <math.h>
#include <stdlib.h> // qsort (the fragmentation's visiting order)

#include "common/log.h"
#include "memory/cmemory.h"       // TryAllocateBytes / Deallocate (the break's scratch arrays)
#include "world/matter_body.h"    // The tuning (jaggedness, looseness, fragment sizes)
#include "world/matter_debris.h"  // MATTER_MAX_PARTICLES

// The face directions of a cell, in the order of MatterFace.direction (+x, -x, +y, -y, +z, -z).
static const int kFaceStep[MATTER_FACE_DIRECTIONS][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
// What SplitRegions decides for each group of cells (stored over the group's cell count once that has been used).
#define REGION_KEEP 0       // Stays in the parent
#define REGION_PARTICLES -1 // Becomes particles
#define REGION_BODY -2      // Becomes a new object

float MatterBreak_CellHash(int index, unsigned int salt)
{
    unsigned int x = ((unsigned int)index * 2654435761u) + (salt * 0x9E3779B9u);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return (float)(x >> 8) / 16777216.0f; // The top 24 bits fit a float exactly
}

Vector3d MatterBreak_CellCentre(const MatterGrid *grid, int x, int y, int z)
{
    return (Vector3d){grid->origin.x + (((float)x + 0.5f) * grid->cell_size),
                      grid->origin.y + (((float)y + 0.5f) * grid->cell_size),
                      grid->origin.z + (((float)z + 0.5f) * grid->cell_size)};
}

Vector3d MatterBreak_GridCentroid(const MatterGrid *grid)
{
    Vector3d sum = {0.0f, 0.0f, 0.0f};
    int count = 0;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                if (MatterGrid_CellAt(grid, x, y, z))
                {
                    sum = VectorSum_3d(sum, MatterBreak_CellCentre(grid, x, y, z));
                    count++;
                }
            }
        }
    }
    return count > 0 ? VectorScale_3d(sum, 1.0f / (float)count)
                     : MatterBreak_CellCentre(grid, grid->dim_x / 2, grid->dim_y / 2, grid->dim_z / 2);
}

// ---- Local boxes ----------------------------------------------------------------------------------------------------
// A break only touches the cells near its hit, so its work is done over a box of the grid rather than the whole grid:
// the scratch arrays are sized to the box (stored x fastest, like a grid) and the loops visit only the box. The cost of a
// break then follows the size of the hit, not the size of the object.
typedef struct CellBox
{
    int lo[3], hi[3]; // Inclusive cell range on each axis (x, y, z), inside the grid
    int dim[3];       // hi - lo + 1 on each axis
} CellBox;

// The number of cells in the box.
static int BoxCellCount(const CellBox *box)
{
    return box->dim[0] * box->dim[1] * box->dim[2];
}

// The box-local index of grid cell (x, y, z), which must lie in the box (x fastest, then y, then z).
static int BoxIndex(const CellBox *box, int x, int y, int z)
{
    return (((z - box->lo[2]) * box->dim[1]) + (y - box->lo[1])) * box->dim[0] + (x - box->lo[0]);
}

// Whether grid cell (x, y, z) lies in the box.
static bool BoxContains(const CellBox *box, int x, int y, int z)
{
    return x >= box->lo[0] && x <= box->hi[0] && y >= box->lo[1] && y <= box->hi[1] && z >= box->lo[2] &&
           z <= box->hi[2];
}

// The box grown by `by` cells on every side, clamped to the grid.
static CellBox GrowBox(const CellBox *box, int by, const MatterGrid *grid)
{
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    CellBox grown;
    for (int a = 0; a < 3; a++)
    {
        grown.lo[a] = (box->lo[a] - by > 0) ? box->lo[a] - by : 0;
        grown.hi[a] = (box->hi[a] + by < dims[a] - 1) ? box->hi[a] + by : dims[a] - 1;
        grown.dim[a] = grown.hi[a] - grown.lo[a] + 1;
    }
    return grown;
}

// The box of cells a hit of `radius` at `centre` can reach at its widest (jagged) edge for `brittleness` (the most
// brittle material's, so every cell's edge fits), clamped to the grid. False when the reach misses the grid entirely.
static bool HitBox(const MatterGrid *grid, float brittleness, Vector3d centre, float radius, CellBox *out)
{
    const float reach = radius * (1.0f + (MATTER_JAGGEDNESS * brittleness * 0.5f));
    const float centre_axis[3] = {centre.x, centre.y, centre.z};
    const float origin_axis[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    for (int a = 0; a < 3; a++)
    {
        // Clamped as floats first, so a far-off centre cannot overflow the conversion to int.
        const float lowest = (centre_axis[a] - reach - origin_axis[a]) / grid->cell_size;
        const float highest = (centre_axis[a] + reach - origin_axis[a]) / grid->cell_size;
        out->lo[a] = (int)floorf(fminf(fmaxf(lowest, 0.0f), (float)dims[a]));
        out->hi[a] = (int)floorf(fminf(fmaxf(highest, -1.0f), (float)(dims[a] - 1)));
        if (out->hi[a] < out->lo[a])
        {
            return false;
        }
        out->dim[a] = out->hi[a] - out->lo[a] + 1;
    }
    return true;
}

// Mark in `removed` (one byte per cell of the `work` box, 1 = hit) every matter cell of the `hit` box whose centre lies
// within the radius of `centre`. The edge is roughened: a cell goes when its distance is below
// radius * reach * (1 + jaggedness * brittleness * (hash - 0.5)), with the reach (see MatterBreak_Apply) and
// brittleness of the cell's own material, so harder matter holds out nearer the centre, brittle matter breaks raggedly,
// and the same cell always decides the same way (the hash is of the cell's grid index). Returns the count.
static int MarkHitCells(const MatterGrid *grid, const MatterPalette *palette, Vector3d centre, float radius,
                        const float reach_factor[MATTER_MAX_MATERIALS + 1], const CellBox *hit, const CellBox *work,
                        unsigned char *removed)
{
    int count = 0;
    for (int z = hit->lo[2]; z <= hit->hi[2]; z++)
    {
        for (int y = hit->lo[1]; y <= hit->hi[1]; y++)
        {
            for (int x = hit->lo[0]; x <= hit->hi[0]; x++)
            {
                const int material = MatterGrid_MaterialAt(grid, x, y, z);
                if (material == MATTER_NO_MATERIAL)
                {
                    continue;
                }
                const float brittleness = MatterPalette_Substance(palette, material)->brittleness;
                const int index = MatterGrid_Index(grid, x, y, z); // Hashed, so each cell decides the same way
                const float distance = VectorMagnitude_3d(VectorDiff_3d(MatterBreak_CellCentre(grid, x, y, z), centre));
                const float edge = radius * reach_factor[material] *
                                   (1.0f + (MATTER_JAGGEDNESS * brittleness * (MatterBreak_CellHash(index, 0) - 0.5f)));
                if (distance < edge)
                {
                    removed[BoxIndex(work, x, y, z)] = 1;
                    count++;
                }
            }
        }
    }
    return count;
}

// Cohesion pass: mark in `removed` (as 2) every surviving cell that touches a hit cell (1) and has fewer face neighbours
// than floor((1 - cohesion) * MATTER_LOOSE_MAX_NEIGHBOURS + 0.5): cohesion 1 loses none, 0.5 the cells hanging by one
// face, 0 those with fewer than three neighbours. A single pass judged against the state after the hit, so it never
// cascades (a loose cell still counts as a neighbour of the others). Each cell is judged by its own material's cohesion.
// Only the `work` box (the hit box grown by one cell) is visited: a cell touching a hit cell is never further out.
// Returns the count.
static int MarkLooseCells(const MatterGrid *grid, const MatterPalette *palette, const CellBox *work, unsigned char *removed)
{
    // The neighbour limit of each material, worked out once.
    int limits[MATTER_MAX_MATERIALS + 1] = {0};
    bool any = false;
    for (int material = 1; material <= MATTER_MAX_MATERIALS; material++)
    {
        const float cohesion = MatterPalette_Substance(palette, material)->cohesion;
        limits[material] = (int)floorf(((1.0f - cohesion) * (float)MATTER_LOOSE_MAX_NEIGHBOURS) + 0.5f);
        any = any || limits[material] > 0;
    }
    if (!any)
    {
        return 0;
    }
    int count = 0;
    for (int z = work->lo[2]; z <= work->hi[2]; z++)
    {
        for (int y = work->lo[1]; y <= work->hi[1]; y++)
        {
            for (int x = work->lo[0]; x <= work->hi[0]; x++)
            {
                const int local = BoxIndex(work, x, y, z);
                const int material = MatterGrid_MaterialAt(grid, x, y, z);
                if (material == MATTER_NO_MATERIAL || removed[local])
                {
                    continue;
                }
                const int limit = limits[material];
                if (limit <= 0)
                {
                    continue;
                }
                int neighbours = 0;
                bool touches_hit = false;
                for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                {
                    const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
                    if (!MatterGrid_IsSolid(grid, nx, ny, nz))
                    {
                        continue;
                    }
                    // Hit cells all lie inside the box, so a neighbour outside it is never one.
                    if (BoxContains(work, nx, ny, nz) && removed[BoxIndex(work, nx, ny, nz)] == 1)
                    {
                        touches_hit = true;
                    }
                    else
                    {
                        neighbours++;
                    }
                }
                if (touches_hit && neighbours < limit)
                {
                    removed[local] = 2;
                    count++;
                }
            }
        }
    }
    return count;
}

// Deal with every group of cells of `source` that is not kept in the parent. `labels` are the face-connected groups
// 1 .. label_count (labels[index] 0 for an empty cell). With `keep_largest` the biggest group is the one that stays (its
// number is returned; nothing is done to it); otherwise every group is dealt with and 0 is returned. A group of fewer
// than MATTER_MIN_BODY_CELLS cells (or any group once `debris_ids`, when given, holds `max_debris`) becomes particles; a
// larger one becomes a new object through the sink, its id added to `debris_ids` when that is not NULL. Each is pushed at
// `kick`; a spawn that fails falls back to particles. The caller removes the groups from the parent's grid.
static int SplitRegions(const MatterGrid *source, const int *labels, int label_count, bool keep_largest, float kick,
                        int max_debris, const MatterBreakSink *sink, EntityId *debris_ids, int *debris_count)
{
    const int cell_count = MatterGrid_CellCount(source);
    int *decision = (int *)TryAllocateBytes((size_t)(label_count + 1) * sizeof(int)); // Cell count, then the decision
    if (!decision)
    {
        LOG_WARN("MATTER: out of memory splitting an object; its pieces stay together\n");
        return keep_largest ? -1 : 0;
    }
    for (int label = 0; label <= label_count; label++)
    {
        decision[label] = 0;
    }
    for (int i = 0; i < cell_count; i++)
    {
        if (labels[i] > 0)
        {
            decision[labels[i]]++;
        }
    }
    int keep = 0;
    if (keep_largest)
    {
        for (int label = 1; label <= label_count; label++)
        {
            if (keep == 0 || decision[label] > decision[keep])
            {
                keep = label;
            }
        }
    }
    // Decide each group: stays, particles, or an object (a debris object only while there is room for it).
    int reserved = 0;
    for (int label = 1; label <= label_count; label++)
    {
        if (label == keep)
        {
            decision[label] = REGION_KEEP;
        }
        else if (decision[label] >= MATTER_MIN_BODY_CELLS && (!debris_ids || *debris_count + reserved < max_debris))
        {
            decision[label] = REGION_BODY;
            reserved++;
        }
        else
        {
            decision[label] = REGION_PARTICLES;
        }
    }
    // Objects first (a failure turns that group into particles), then every particle group in one pass over the cells.
    for (int label = 1; label <= label_count; label++)
    {
        if (decision[label] != REGION_BODY)
        {
            continue;
        }
        const MatterGridId extracted = MatterGrid_Extract(source, labels, label);
        const EntityId id = (extracted != MATTER_NO_GRID) ? sink->spawn(sink->context, extracted, kick) : INVALID_ENTITY_ID;
        if (id == INVALID_ENTITY_ID)
        {
            MatterGrid_Release(extracted);
            decision[label] = REGION_PARTICLES;
        }
        else if (debris_ids)
        {
            debris_ids[(*debris_count)++] = id;
        }
    }
    for (int z = 0; z < source->dim_z; z++)
    {
        for (int y = 0; y < source->dim_y; y++)
        {
            for (int x = 0; x < source->dim_x; x++)
            {
                const int label = labels[MatterGrid_Index(source, x, y, z)];
                if (label > 0 && decision[label] == REGION_PARTICLES)
                {
                    sink->particle(sink->context, source, x, y, z, kick);
                }
            }
        }
    }
    Deallocate((void **)&decision, (size_t)(label_count + 1) * sizeof(int));
    return keep;
}

// ---- Fragmentation (see world/matter_body.h) -----------------------------------------------------------------------
// Fragmentation tries this many times, each with fragments MATTER_FRAGMENT_ENLARGE times larger, to fit the particles a
// world keeps.
#define MATTER_FRAGMENT_ATTEMPTS 4
#define MATTER_FRAGMENT_ENLARGE 1.6f
// One matter cell in the fragmentation's visiting order: its index and the hashed key it is sorted by.
typedef struct FragmentOrder
{
    float key;
    int index;
} FragmentOrder;

// qsort order of two FragmentOrder entries: by key, then by index (so equal keys still sort the same everywhere).
static int CompareFragmentOrder(const void *a, const void *b)
{
    const FragmentOrder *first = (const FragmentOrder *)a;
    const FragmentOrder *second = (const FragmentOrder *)b;
    if (first->key != second->key)
    {
        return (first->key < second->key) ? -1 : 1;
    }
    return (first->index > second->index) - (first->index < second->index);
}

// The x, y, z of cell `index` of `grid` (x fastest).
static void CellCoords(const MatterGrid *grid, int index, int *x, int *y, int *z)
{
    *x = index % grid->dim_x;
    *y = (index / grid->dim_x) % grid->dim_y;
    *z = index / (grid->dim_x * grid->dim_y);
}

// Cut the matter of `grid` into fragments, labelled 1 .. n in `labels` (one per cell, 0 for an empty one), and return n.
// The cells are visited in an order shuffled by `seed` (a fixed order would grow every fragment the same way along the
// lattice). Each cell not yet in a fragment starts one, which flood-fills (through faces, over `queue`) every unclaimed
// cell whose centre lies within half the fragment size of the starting cell's, so a fragment is always connected. That
// size is `size` at `centre`, growing to (1 + MATTER_FRAGMENT_GROWTH) times it at `radius` and beyond, varied by
// +-variation/2 from the starting cell's hash; never under one cell. `order` and `queue` hold one entry per cell.
static int FragmentCells(const MatterGrid *grid, Vector3d centre, float radius, float size, float variation,
                         unsigned int seed, int *labels, FragmentOrder *order, int *queue)
{
    const int cell_count = MatterGrid_CellCount(grid);
    int solid = 0;
    for (int i = 0; i < cell_count; i++)
    {
        labels[i] = 0;
        int x, y, z;
        CellCoords(grid, i, &x, &y, &z);
        if (MatterGrid_CellAt(grid, x, y, z))
        {
            order[solid++] = (FragmentOrder){.key = MatterBreak_CellHash(i, seed), .index = i};
        }
    }
    qsort(order, (size_t)solid, sizeof *order, CompareFragmentOrder);
    int fragments = 0;
    for (int k = 0; k < solid; k++)
    {
        const int start = order[k].index;
        if (labels[start])
        {
            continue; // Already taken by an earlier fragment
        }
        int x, y, z;
        CellCoords(grid, start, &x, &y, &z);
        const Vector3d seed_point = MatterBreak_CellCentre(grid, x, y, z);
        const float edge = fminf(VectorMagnitude_3d(VectorDiff_3d(seed_point, centre)) / radius, 1.0f);
        const float here = size * (1.0f + (MATTER_FRAGMENT_GROWTH * edge)) *
                           (1.0f + (variation * (MatterBreak_CellHash(start, seed + 7u) - 0.5f)));
        const float reach = fmaxf(here * 0.5f, grid->cell_size * 0.5f);
        // Flood-fill the fragment from its starting cell.
        labels[start] = ++fragments;
        int head = 0, tail = 0;
        queue[tail++] = start;
        while (head < tail)
        {
            CellCoords(grid, queue[head++], &x, &y, &z);
            for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
            {
                const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
                if (!MatterGrid_IsSolid(grid, nx, ny, nz))
                {
                    continue;
                }
                const int next = MatterGrid_Index(grid, nx, ny, nz);
                if (!labels[next] &&
                    VectorMagnitude_3d(VectorDiff_3d(MatterBreak_CellCentre(grid, nx, ny, nz), seed_point)) <= reach)
                {
                    labels[next] = fragments;
                    queue[tail++] = next;
                }
            }
        }
    }
    return fragments;
}

// How many cells of the fragments 1 .. `count` in `labels` (`cell_count` entries) would fly as particles: those in
// fragments of fewer than MATTER_MIN_BODY_CELLS cells. 0 when the scratch memory cannot be had.
static int ParticleCellCount(const int *labels, int cell_count, int count)
{
    int *sizes = (int *)TryAllocateBytes((size_t)(count + 1) * sizeof(int));
    if (!sizes)
    {
        return 0;
    }
    for (int i = 0; i <= count; i++)
    {
        sizes[i] = 0;
    }
    for (int i = 0; i < cell_count; i++)
    {
        sizes[labels[i]]++;
    }
    int particles = 0;
    for (int label = 1; label <= count; label++)
    {
        particles += (sizes[label] < MATTER_MIN_BODY_CELLS) ? sizes[label] : 0;
    }
    Deallocate((void **)&sizes, (size_t)(count + 1) * sizeof(int));
    return particles;
}

// Cut the removed matter `taken` into fragments for a break centred on `centre` with `radius`, by the substance and
// `severity` (world/matter_body.h), labelled in `labels` (one per cell); returns how many. Fragments are made larger
// until their particles fit MATTER_MAX_PARTICLES (at most MATTER_FRAGMENT_ATTEMPTS tries). Without scratch memory the
// matter's connected clumps are the fragments.
static int FragmentRemoved(const MatterGrid *taken, const Substance *substance, Vector3d centre, float radius,
                           float severity, unsigned int seed, int *labels)
{
    const int cell_count = MatterGrid_CellCount(taken);
    FragmentOrder *order = (FragmentOrder *)TryAllocateBytes((size_t)cell_count * sizeof(FragmentOrder));
    int *queue = order ? (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)) : NULL;
    int count = 0;
    if (queue)
    {
        float size = MATTER_FRAGMENT_SIZE * (0.25f + (1.5f * substance->cohesion)) * (1.25f - substance->brittleness) /
                     (1.0f + fmaxf(severity, 0.0f));
        for (int attempt = 0; attempt < MATTER_FRAGMENT_ATTEMPTS; attempt++, size *= MATTER_FRAGMENT_ENLARGE)
        {
            count = FragmentCells(taken, centre, radius, size, substance->variation, seed, labels, order, queue);
            if (ParticleCellCount(labels, cell_count, count) <= MATTER_MAX_PARTICLES)
            {
                break;
            }
        }
    }
    else
    {
        count = MatterGrid_LabelIslands(taken, labels);
    }
    if (queue)
    {
        Deallocate((void **)&queue, (size_t)cell_count * sizeof(int));
    }
    if (order)
    {
        Deallocate((void **)&order, (size_t)cell_count * sizeof(FragmentOrder));
    }
    return count;
}

// ---- Survivor connectivity ------------------------------------------------------------------------------------------
// Removing cells can only split the survivors through the hole: every piece cut off must touch a removed cell. So the
// survivors touching the hole (the SEEDS) decide it. When one flood fill from any seed reaches all the others, nothing
// was cut off, and the fill stops there. It is kept to a box MATTER_SEED_CHECK_MARGIN cells round the seeds, with scratch
// the size of that box. When the seeds do not all meet there, the break has usually cut a few chips off, which the same
// box settles (SplitNearHole). Only when it cannot (the object may join up beyond the box) does a fill over the whole
// grid decide, and a split it finds then costs a full labelling of the grid.
#define MATTER_SEED_CHECK_MARGIN 2

// Mark in `seeds` (one byte per cell of `seed_box`, the work box grown by one) every surviving matter cell with a face
// neighbour in `removed` (the work box's marks). Returns the count; *first receives one seed's grid index.
static int MarkSeeds(const MatterGrid *grid, const CellBox *work, const unsigned char *removed, const CellBox *seed_box,
                     unsigned char *seeds, int *first)
{
    int count = 0;
    for (int z = seed_box->lo[2]; z <= seed_box->hi[2]; z++)
    {
        for (int y = seed_box->lo[1]; y <= seed_box->hi[1]; y++)
        {
            for (int x = seed_box->lo[0]; x <= seed_box->hi[0]; x++)
            {
                if (!MatterGrid_CellAt(grid, x, y, z))
                {
                    continue; // Empty, or removed (removed cells have already left the grid)
                }
                for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                {
                    const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
                    if (BoxContains(work, nx, ny, nz) && removed[BoxIndex(work, nx, ny, nz)])
                    {
                        seeds[BoxIndex(seed_box, x, y, z)] = 1;
                        *first = MatterGrid_Index(grid, x, y, z);
                        count++;
                        break;
                    }
                }
            }
        }
    }
    return count;
}

// Whether every seed is face-connected to the seed at grid index `first` through the grid's matter inside `region`
// (a box of the grid): 1 yes, 0 not within the region (the survivors may have split, or join only further out), -1 out
// of memory. A breadth-first flood fill over the region's matter that stops as soon as it has met all `seed_count`
// seeds. The scratch (a visited bit and a queue entry per region cell) is sized to the region, not the grid.
static int SeedsConnected(const MatterGrid *grid, const CellBox *region, const CellBox *seed_box,
                          const unsigned char *seeds, int seed_count, int first)
{
    const int cell_count = BoxCellCount(region);
    const size_t visited_bytes = ((size_t)cell_count + 7u) / 8u;
    unsigned char *visited = (unsigned char *)TryAllocateBytes(visited_bytes); // Zeroed: nothing visited
    // The queue may in the worst case hold every region cell; the memory is only touched as far as the fill gets.
    int *queue = visited ? (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)) : NULL;
    if (!queue)
    {
        if (visited)
        {
            Deallocate((void **)&visited, visited_bytes);
        }
        return -1;
    }
    // Queue entries and visited bits are region-local indices (BoxIndex); bit `i & 7` of byte `i >> 3` marks cell i.
    int fx, fy, fz;
    CellCoords(grid, first, &fx, &fy, &fz);
    const int start = BoxIndex(region, fx, fy, fz);
    visited[start >> 3] |= (unsigned char)(1u << (start & 7));
    queue[0] = start;
    int head = 0, tail = 1, found = 1;
    while (head < tail && found < seed_count)
    {
        // The region-local index back to grid coordinates.
        const int index = queue[head++];
        const int x = region->lo[0] + (index % region->dim[0]);
        const int y = region->lo[1] + ((index / region->dim[0]) % region->dim[1]);
        const int z = region->lo[2] + (index / (region->dim[0] * region->dim[1]));
        for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
        {
            const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
            if (!BoxContains(region, nx, ny, nz) || !MatterGrid_CellAt(grid, nx, ny, nz))
            {
                continue;
            }
            const int next = BoxIndex(region, nx, ny, nz);
            const unsigned char bit = (unsigned char)(1u << (next & 7));
            if (visited[next >> 3] & bit)
            {
                continue;
            }
            visited[next >> 3] |= bit;
            queue[tail++] = next;
            if (BoxContains(seed_box, nx, ny, nz) && seeds[BoxIndex(seed_box, nx, ny, nz)])
            {
                found++;
            }
        }
    }
    Deallocate((void **)&queue, (size_t)cell_count * sizeof(int));
    Deallocate((void **)&visited, visited_bytes);
    return (found >= seed_count) ? 1 : 0;
}
// The survivors have (or may have) split: label the whole grid's groups; the largest stays, any other becomes an object
// or particles through the sink and leaves the grid.
static void SplitSurvivors(MatterGrid *grid, const MatterBreakSink *sink)
{
    const int cell_count = MatterGrid_CellCount(grid);
    int *labels = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int));
    if (!labels)
    {
        LOG_WARN("MATTER: out of memory splitting an object; its pieces stay together\n");
        return;
    }
    const int island_count = MatterGrid_LabelIslands(grid, labels);
    if (island_count > 1)
    {
        const int keep = SplitRegions(grid, labels, island_count, true, 0.0f, 0, sink, NULL, NULL);
        for (int z = 0; keep > 0 && z < grid->dim_z; z++)
        {
            for (int y = 0; y < grid->dim_y; y++)
            {
                for (int x = 0; x < grid->dim_x; x++)
                {
                    const int label = labels[MatterGrid_Index(grid, x, y, z)];
                    if (label > 0 && label != keep)
                    {
                        MatterGrid_Set(grid, x, y, z, false);
                    }
                }
            }
        }
    }
    Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
}

// The survivors near the hole have split: settle it inside the box `near` alone when that is enough, instead of labelling
// the whole grid. The box's matter is labelled into face-connected groups (a flood fill kept to the box). A group that
// reaches a side of the box inside the grid is OPEN (it may go on beyond); one that does not lies wholly in the box, so
// nothing outside can join it. With one open group (the rest of the object), every other group was cut off by the
// break: unless one is as large as the open group's part in the box (then the largest is not known), they are cut out
// through a copy of the box (SplitRegions: objects or particles, as SplitSurvivors would) and leave the grid. With no
// open group the object lies wholly in the box and its largest group stays. With two or more open groups they may join
// beyond the box, so only the whole grid can tell. Returns 1 when it was settled here, 0 when the whole grid must
// decide, -1 when memory runs out.
static int SplitNearHole(MatterGrid *grid, const CellBox *near, const MatterBreakSink *sink)
{
    const int cell_count = BoxCellCount(near);
    int *labels = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)); // Zeroed: unlabelled
    int *queue = labels ? (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)) : NULL;
    if (!queue)
    {
        if (labels)
        {
            Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
        }
        return -1;
    }
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    // A side of the box is inside the grid (matter may go on through it) when the box stops short of the grid's edge.
    const bool open_low[3] = {near->lo[0] > 0, near->lo[1] > 0, near->lo[2] > 0};
    const bool open_high[3] = {near->hi[0] < dims[0] - 1, near->hi[1] < dims[1] - 1, near->hi[2] < dims[2] - 1};
    int label_count = 0, open_count = 0, open_label = 0, open_size = 0, largest = 0, largest_size = 0;
    int closed_largest = 0;
    for (int z = near->lo[2]; z <= near->hi[2]; z++)
    {
        for (int y = near->lo[1]; y <= near->hi[1]; y++)
        {
            for (int x = near->lo[0]; x <= near->hi[0]; x++)
            {
                const int start = BoxIndex(near, x, y, z);
                if (labels[start] != 0 || !MatterGrid_CellAt(grid, x, y, z))
                {
                    continue;
                }
                // A new group: flood it within the box, counting its cells and whether it reaches an open side.
                const int label = ++label_count;
                labels[start] = label;
                queue[0] = start;
                int head = 0, tail = 1;
                bool open = false;
                while (head < tail)
                {
                    const int index = queue[head++];
                    const int c[3] = {near->lo[0] + (index % near->dim[0]), near->lo[1] + ((index / near->dim[0]) % near->dim[1]),
                                      near->lo[2] + (index / (near->dim[0] * near->dim[1]))};
                    for (int a = 0; a < 3 && !open; a++)
                    {
                        open = (c[a] == near->lo[a] && open_low[a]) || (c[a] == near->hi[a] && open_high[a]);
                    }
                    for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                    {
                        const int nx = c[0] + kFaceStep[d][0], ny = c[1] + kFaceStep[d][1], nz = c[2] + kFaceStep[d][2];
                        if (!BoxContains(near, nx, ny, nz) || !MatterGrid_CellAt(grid, nx, ny, nz))
                        {
                            continue;
                        }
                        const int next = BoxIndex(near, nx, ny, nz);
                        if (labels[next] == 0)
                        {
                            labels[next] = label;
                            queue[tail++] = next;
                        }
                    }
                }
                if (open)
                {
                    open_count++;
                    open_label = label;
                    open_size = tail;
                }
                else if (tail > closed_largest)
                {
                    closed_largest = tail;
                }
                if (tail > largest_size)
                {
                    largest = label;
                    largest_size = tail;
                }
            }
        }
    }
    Deallocate((void **)&queue, (size_t)cell_count * sizeof(int));
    // Which group stays, or whether the whole grid must decide.
    int keep = 0;
    if (open_count == 1 && closed_largest < open_size)
    {
        keep = open_label;
    }
    else if (open_count == 0)
    {
        keep = largest;
    }
    if (keep == 0)
    {
        Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
        return 0;
    }
    // The cut-off groups as a grid of their own, the size of the box and on the parent's lattice (so the sink places
    // what it makes where the cells were), labelled as in the box with the kept group left out. They leave the parent.
    const float s = grid->cell_size;
    const Vector3d origin = {grid->origin.x + (s * (float)near->lo[0]), grid->origin.y + (s * (float)near->lo[1]),
                             grid->origin.z + (s * (float)near->lo[2])};
    const MatterGridId cut_id = MatterGrid_Create(near->dim[0], near->dim[1], near->dim[2], s, origin);
    MatterGrid *cut = MatterGrid_Get(cut_id);
    if (!cut)
    {
        Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
        return -1;
    }
    for (int z = near->lo[2]; z <= near->hi[2]; z++)
    {
        for (int y = near->lo[1]; y <= near->hi[1]; y++)
        {
            for (int x = near->lo[0]; x <= near->hi[0]; x++)
            {
                int *label = &labels[BoxIndex(near, x, y, z)];
                if (*label == keep)
                {
                    *label = 0;
                }
                else if (*label > 0)
                {
                    MatterGrid_SetMaterial(cut, x - near->lo[0], y - near->lo[1], z - near->lo[2],
                                           MatterGrid_MaterialAt(grid, x, y, z));
                    MatterGrid_Set(grid, x, y, z, false);
                }
            }
        }
    }
    SplitRegions(cut, labels, label_count, false, 0.0f, 0, sink, NULL, NULL);
    MatterGrid_Release(cut_id);
    Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
    return 1;
}

const Substance *MatterBreak_StruckSubstance(const MatterGrid *grid, const MatterPalette *palette, Vector3d point)
{
    // The cells within two cells of the point (clamped to the grid), nearest centre first.
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const float at[3] = {point.x, point.y, point.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int lo[3], hi[3];
    for (int a = 0; a < 3; a++)
    {
        const float cell = (at[a] - origin[a]) / grid->cell_size;
        lo[a] = (int)floorf(fminf(fmaxf(cell - 2.0f, 0.0f), (float)dims[a]));
        hi[a] = (int)floorf(fminf(fmaxf(cell + 2.0f, -1.0f), (float)(dims[a] - 1)));
    }
    int best = MATTER_NO_MATERIAL;
    float best_distance = INFINITY;
    for (int z = lo[2]; z <= hi[2]; z++)
    {
        for (int y = lo[1]; y <= hi[1]; y++)
        {
            for (int x = lo[0]; x <= hi[0]; x++)
            {
                const int material = MatterGrid_MaterialAt(grid, x, y, z);
                if (material == MATTER_NO_MATERIAL)
                {
                    continue;
                }
                const float distance = VectorMagnitude_3d(VectorDiff_3d(MatterBreak_CellCentre(grid, x, y, z), point));
                if (distance < best_distance)
                {
                    best_distance = distance;
                    best = material;
                }
            }
        }
    }
    return MatterPalette_Substance(palette, (best != MATTER_NO_MATERIAL) ? best : 1);
}

int MatterBreak_Apply(MatterGrid *grid, const MatterPalette *palette, Vector3d centre, float radius, float severity,
                      unsigned int seed, float kick, int max_debris, const MatterBreakSink *sink, EntityId *debris_ids,
                      int *debris_count)
{
    *debris_count = 0;
    if (!grid || !palette || !sink || !(radius > 0.0f) || !isfinite(radius))
    {
        return 0;
    }
    // The struck substance sizes the fragments. `radius` is the struck matter's; each material's REACH scales it by
    // how much energy that material needs per volume compared with the struck one (its hardness): the energy that
    // clears a ball (or, one cell deep, a disc) of struck matter clears one of (h_struck / h)^(1/3) (or ^(1/2)) times
    // the radius of a material of hardness h. The widest reach and the most brittle material bound the box.
    const Substance *substance = MatterBreak_StruckSubstance(grid, palette, centre);
    const float exponent = (grid->dim_z == 1) ? 0.5f : (1.0f / 3.0f);
    float reach_factor[MATTER_MAX_MATERIALS + 1] = {0.0f};
    float widest = 0.0f, brittleness = 0.0f;
    for (int material = 1; material <= MATTER_MAX_MATERIALS; material++)
    {
        const Substance *own = MatterPalette_Substance(palette, material);
        reach_factor[material] = powf(substance->hardness / own->hardness, exponent);
        if (material <= palette->count)
        {
            widest = fmaxf(widest, reach_factor[material]);
            brittleness = fmaxf(brittleness, own->brittleness);
        }
    }
    // The boxes the break works in: the hit's widest reach, then one cell more for the loose cells around it.
    CellBox hit;
    if (!HitBox(grid, brittleness, centre, radius * widest, &hit))
    {
        return 0;
    }
    const CellBox work = GrowBox(&hit, 1, grid);
    const int work_count = BoxCellCount(&work);
    // Which cells go: the hit, then the loose ones (marked per cell of the work box).
    unsigned char *removed = (unsigned char *)TryAllocateBytes((size_t)work_count);
    if (!removed)
    {
        return 0;
    }
    MemorySet(removed, 0, (size_t)work_count);
    int removed_count = MarkHitCells(grid, palette, centre, radius, reach_factor, &hit, &work, removed);
    if (removed_count == 0)
    {
        Deallocate((void **)&removed, (size_t)work_count);
        return 0;
    }
    removed_count += MarkLooseCells(grid, palette, &work, removed);
    // The removed matter as a grid of its own, the size of the work box and placed on the parent's lattice (its cell
    // (0, 0, 0) is the box's first cell), so its groups are found and cut out like the survivors'. The cells leave the
    // parent's grid as they are copied.
    const Vector3d taken_origin = {grid->origin.x + ((float)work.lo[0] * grid->cell_size),
                                   grid->origin.y + ((float)work.lo[1] * grid->cell_size),
                                   grid->origin.z + ((float)work.lo[2] * grid->cell_size)};
    const MatterGridId taken_id = MatterGrid_Create(work.dim[0], work.dim[1], work.dim[2], grid->cell_size, taken_origin);
    MatterGrid *taken = MatterGrid_Get(taken_id);
    if (!taken)
    {
        Deallocate((void **)&removed, (size_t)work_count);
        return 0;
    }
    for (int z = work.lo[2]; z <= work.hi[2]; z++)
    {
        for (int y = work.lo[1]; y <= work.hi[1]; y++)
        {
            for (int x = work.lo[0]; x <= work.hi[0]; x++)
            {
                if (removed[BoxIndex(&work, x, y, z)])
                {
                    // The cell moves with its material.
                    MatterGrid_SetMaterial(taken, x - work.lo[0], y - work.lo[1], z - work.lo[2],
                                           MatterGrid_MaterialAt(grid, x, y, z));
                    MatterGrid_Set(grid, x, y, z, false);
                }
            }
        }
    }
    // The survivors: a split is only possible when two or more seeds exist and the fill cannot join them all. Without
    // memory for the check, the full labelling decides.
    if (grid->solid_count > 0)
    {
        const CellBox seed_box = GrowBox(&work, 1, grid);
        const int seed_cells = BoxCellCount(&seed_box);
        unsigned char *seeds = (unsigned char *)TryAllocateBytes((size_t)seed_cells);
        int connected = -1;
        if (seeds)
        {
            MemorySet(seeds, 0, (size_t)seed_cells);
            int first = -1;
            const int seed_count = MarkSeeds(grid, &work, removed, &seed_box, seeds, &first);
            if (seed_count > 1)
            {
                // Round the hole first: seeds that meet inside a box a few cells wider than it are connected (a path
                // there is a path in the grid), which is nearly always so and cheap. Only otherwise does the whole grid
                // decide (a real split, or matter that joins only the long way round).
                const CellBox near = GrowBox(&seed_box, MATTER_SEED_CHECK_MARGIN, grid);
                connected = SeedsConnected(grid, &near, &seed_box, seeds, seed_count, first);
                // Not joined round the hole: usually a few chips cut off, settled inside the same box.
                if (connected == 0 && SplitNearHole(grid, &near, sink) == 1)
                {
                    connected = 1;
                }
                const bool whole = near.dim[0] == grid->dim_x && near.dim[1] == grid->dim_y && near.dim[2] == grid->dim_z;
                if (connected == 0 && !whole)
                {
                    const CellBox all = {.lo = {0, 0, 0},
                                         .hi = {grid->dim_x - 1, grid->dim_y - 1, grid->dim_z - 1},
                                         .dim = {grid->dim_x, grid->dim_y, grid->dim_z}};
                    connected = SeedsConnected(grid, &all, &seed_box, seeds, seed_count, first);
                }
            }
            else
            {
                connected = 1;
            }
            Deallocate((void **)&seeds, (size_t)seed_cells);
        }
        if (connected != 1)
        {
            SplitSurvivors(grid, sink);
        }
    }
    Deallocate((void **)&removed, (size_t)work_count);
    // The removed matter, cut into fragments (fine near the hit, coarse further out, by the substance and the severity).
    const int taken_count = MatterGrid_CellCount(taken);
    int *labels = (int *)TryAllocateBytes((size_t)taken_count * sizeof(int));
    if (labels)
    {
        const int fragment_count = FragmentRemoved(taken, substance, centre, radius, severity, seed, labels);
        if (fragment_count > 0)
        {
            SplitRegions(taken, labels, fragment_count, false, kick, max_debris, sink, debris_ids, debris_count);
        }
        Deallocate((void **)&labels, (size_t)taken_count * sizeof(int));
    }
    else
    {
        LOG_WARN("MATTER: out of memory splitting an object; the removed matter vanishes\n");
    }
    MatterGrid_Release(taken_id);
    return removed_count;
}
