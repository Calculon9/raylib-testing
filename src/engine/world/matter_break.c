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
                if (grid->cells[MatterGrid_Index(grid, x, y, z)])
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

// Mark in `removed` (one byte per cell, 1 = hit) every matter cell whose centre lies within the radius of `centre`.
// The edge is roughened: a cell goes when its distance is below radius * (1 + jaggedness * brittleness * (hash - 0.5)),
// so brittle matter breaks raggedly and the same cell always decides the same way. Returns the count.
static int MarkHitCells(const MatterGrid *grid, const Substance *substance, Vector3d centre, float radius, unsigned char *removed)
{
    // Only the box the radius can reach (at its widest edge) is visited.
    const float reach = radius * (1.0f + (MATTER_JAGGEDNESS * substance->brittleness * 0.5f));
    const float centre_axis[3] = {centre.x, centre.y, centre.z};
    const float origin_axis[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    const int dims[3] = {grid->dim_x, grid->dim_y, grid->dim_z};
    int low[3], high[3];
    for (int a = 0; a < 3; a++)
    {
        // Clamped as floats first, so a far-off centre cannot overflow the conversion to int.
        const float lowest = (centre_axis[a] - reach - origin_axis[a]) / grid->cell_size;
        const float highest = (centre_axis[a] + reach - origin_axis[a]) / grid->cell_size;
        low[a] = (int)floorf(fminf(fmaxf(lowest, 0.0f), (float)dims[a]));
        high[a] = (int)floorf(fminf(fmaxf(highest, -1.0f), (float)(dims[a] - 1)));
    }
    int count = 0;
    for (int z = low[2]; z <= high[2]; z++)
    {
        for (int y = low[1]; y <= high[1]; y++)
        {
            for (int x = low[0]; x <= high[0]; x++)
            {
                const int index = MatterGrid_Index(grid, x, y, z);
                if (!grid->cells[index])
                {
                    continue;
                }
                const float distance = VectorMagnitude_3d(VectorDiff_3d(MatterBreak_CellCentre(grid, x, y, z), centre));
                const float edge =
                    radius * (1.0f + (MATTER_JAGGEDNESS * substance->brittleness * (MatterBreak_CellHash(index, 0) - 0.5f)));
                if (distance < edge)
                {
                    removed[index] = 1;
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
// cascades (a loose cell still counts as a neighbour of the others). Returns the count.
static int MarkLooseCells(const MatterGrid *grid, float cohesion, unsigned char *removed)
{
    const int limit = (int)floorf(((1.0f - cohesion) * (float)MATTER_LOOSE_MAX_NEIGHBOURS) + 0.5f);
    if (limit <= 0)
    {
        return 0;
    }
    int count = 0;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                const int index = MatterGrid_Index(grid, x, y, z);
                if (!grid->cells[index] || removed[index])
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
                    if (removed[MatterGrid_Index(grid, nx, ny, nz)] == 1)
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
                    removed[index] = 2;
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
        if (grid->cells[i])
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

int MatterBreak_Apply(MatterGrid *grid, const Substance *substance, Vector3d centre, float radius, float severity,
                      unsigned int seed, float kick, int max_debris, const MatterBreakSink *sink, EntityId *debris_ids,
                      int *debris_count)
{
    *debris_count = 0;
    if (!grid || !substance || !sink || !(radius > 0.0f) || !isfinite(radius))
    {
        return 0;
    }
    // Which cells go: the hit, then the loose ones.
    const int cell_count = MatterGrid_CellCount(grid);
    unsigned char *removed = (unsigned char *)TryAllocateBytes((size_t)cell_count);
    if (!removed)
    {
        return 0;
    }
    for (int i = 0; i < cell_count; i++)
    {
        removed[i] = 0;
    }
    int removed_count = MarkHitCells(grid, substance, centre, radius, removed);
    if (removed_count == 0)
    {
        Deallocate((void **)&removed, (size_t)cell_count);
        return 0;
    }
    removed_count += MarkLooseCells(grid, substance->cohesion, removed);
    // The removed matter as a grid of its own (same lattice) so its groups are found and cut out like the survivors';
    // the cells leave the parent's grid as they are copied.
    const MatterGridId taken_id = MatterGrid_Create(grid->dim_x, grid->dim_y, grid->dim_z, grid->cell_size, grid->origin);
    MatterGrid *taken = MatterGrid_Get(taken_id);
    if (!taken)
    {
        Deallocate((void **)&removed, (size_t)cell_count);
        return 0;
    }
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                if (removed[MatterGrid_Index(grid, x, y, z)])
                {
                    MatterGrid_Set(taken, x, y, z, true);
                    MatterGrid_Set(grid, x, y, z, false);
                }
            }
        }
    }
    Deallocate((void **)&removed, (size_t)cell_count);
    int *labels = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int));
    // The survivors: the largest group stays, any other becomes an object or particles and leaves the grid.
    if (labels && grid->solid_count > 0)
    {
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
    }
    // The removed matter, cut into fragments (fine near the hit, coarse further out, by the substance and the severity).
    if (labels)
    {
        const int fragment_count = FragmentRemoved(taken, substance, centre, radius, severity, seed, labels);
        if (fragment_count > 0)
        {
            SplitRegions(taken, labels, fragment_count, false, kick, max_debris, sink, debris_ids, debris_count);
        }
        Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
    }
    else
    {
        LOG_WARN("MATTER: out of memory splitting an object; the removed matter vanishes\n");
    }
    MatterGrid_Release(taken_id);
    return removed_count;
}
