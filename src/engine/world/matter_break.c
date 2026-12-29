/**********************************************************************************************
*
MATTER BREAK MODULE (implementation)
*
The rules moved here from the 3D matter body module unchanged, so a 3D body breaks exactly as before.
*
**********************************************************************************************/
#include "world/matter_break.h"

#include <limits.h> // INT_MAX (no debris limit)
#include <math.h>
#include <stdint.h> // uint16_t / INT32_MAX (the floods' owners and boxes)

#include "common/log.h"
#include "entities/entity_registry.h" // The matter component (the steps both kinds share)
#include "memory/cmemory.h"       // TryAllocateBytes / Deallocate (the break's scratch arrays)
#include "world/matter_body3d.h"    // The tuning (jaggedness, looseness, fragment sizes)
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

Vector3d MatterBreak_AwayFrom(Vector3d point, Vector3d centre, Vector3d outward)
{
    const Vector3d offset = VectorDiff_3d(point, centre);
    const float distance = VectorMagnitude_3d(offset);
    if (distance < 1e-5f)
    {
        return outward;
    }
    const Vector3d sum = VectorSum_3d(VectorScale_3d(offset, 1.0f / distance), outward);
    const float length = VectorMagnitude_3d(sum);
    return (length > 1e-5f) ? VectorScale_3d(sum, 1.0f / length) : outward;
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
        out->lo[a] = (int)floorf(ClampFloat(lowest, 0.0f, (float)dims[a]));
        out->hi[a] = (int)floorf(ClampFloat(highest, -1.0f, (float)(dims[a] - 1)));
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
                        const float reach_factor[MATTER_GRID_MAX_MATERIAL + 1], const CellBox *hit, const CellBox *work,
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
    int limits[MATTER_GRID_MAX_MATERIAL + 1] = {0}; // Indexed by a cell's material; past the palette, material 1's
    bool any = false;
    for (int material = 1; material <= MATTER_GRID_MAX_MATERIAL; material++)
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
// `kick`; a spawn that fails falls back to particles. Particles are thinned to the MATTER_MAX_PARTICLES a world keeps
// (evenly, the rest lost as dust). The caller removes the groups from the parent's grid.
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
    // A world keeps MATTER_MAX_PARTICLES particles, so a break emits at most that many: every `stride`-th particle
    // cell, spread over the whole group (the rest go as dust). Counted first, so the stride is known.
    int particle_cells = 0;
    for (int i = 0; i < cell_count; i++)
    {
        particle_cells += (labels[i] > 0 && decision[labels[i]] == REGION_PARTICLES) ? 1 : 0;
    }
    const int stride = (particle_cells + MATTER_MAX_PARTICLES - 1) / MATTER_MAX_PARTICLES;
    int seen = 0;
    for (int z = 0; particle_cells > 0 && z < source->dim_z; z++)
    {
        for (int y = 0; y < source->dim_y; y++)
        {
            for (int x = 0; x < source->dim_x; x++)
            {
                const int label = labels[MatterGrid_Index(source, x, y, z)];
                if (label > 0 && decision[label] == REGION_PARTICLES && (seen++ % stride) == 0)
                {
                    sink->particle(sink->context, source, x, y, z, kick);
                }
            }
        }
    }
    Deallocate((void **)&decision, (size_t)(label_count + 1) * sizeof(int));
    return keep;
}

// ---- Fragmentation (see world/matter_body3d.h) -----------------------------------------------------------------------

// The x, y, z of cell `index` of `grid` (x fastest).
static void CellCoords(const MatterGrid *grid, int index, int *x, int *y, int *z)
{
    *x = index % grid->dim_x;
    *y = (index / grid->dim_x) % grid->dim_y;
    *z = index / (grid->dim_x * grid->dim_y);
}

// Cut the matter of `grid` into fragments, labelled 1 .. n in `labels` (one per cell, 0 for a cell in none), and return
// n. Each fragment starts from a cell not yet in one and flood-fills (through faces, over `queue`) every unclaimed cell
// whose centre lies within half the fragment size of the starting cell's, so a fragment is always connected. That size
// is `size` at `centre`, growing to (1 + MATTER_FRAGMENT_GROWTH) times it at `radius` and beyond, varied by
// +-variation/2 from the starting cell's hash; never under one cell.
//
// BUDGET. A break shows at most `body_room` debris objects and MATTER_MAX_PARTICLES particles; everything past that is
// DUST, removed without a trace. So the starting cells are drawn in a random order (a partial Fisher-Yates shuffle of
// `cells`, the matter's cell indices: each draw swaps a random remaining cell to the front, so a cell is drawn once and
// no full sort is needed), and drawing stops as soon as both budgets are spent. The cells never reached are left
// unlabelled: dust. A starting cell whose fragment cannot reach MATTER_MIN_BODY_CELLS (its reach holds fewer cell
// centres) would only be particles, so once the particles are spent it is skipped without a fill. A random order keeps
// the fragments and particles spread over the whole hit (a fixed order would grow every fragment the same way along the
// lattice). `cells` and `queue` hold one entry per cell.
static int FragmentCells(const MatterGrid *grid, Vector3d centre, float radius, float size, float variation,
                         unsigned int seed, int body_room, int *labels, int *cells, int *queue)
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
            cells[solid++] = i;
        }
    }
    const float s = grid->cell_size;
    const bool flat = grid->dim_z == 1; // One cell deep: a fragment's reach covers a disc of cells, not a ball
    int fragments = 0, bodies = 0, particles = 0;
    for (int k = 0; k < solid && (bodies < body_room || particles < MATTER_MAX_PARTICLES); k++)
    {
        // Draw a random cell from those not drawn yet (cells k .. solid - 1) and swap it to place k.
        int pick = k + (int)(MatterBreak_CellHash(k, seed) * (float)(solid - k));
        pick = (pick < solid) ? pick : solid - 1;
        const int start = cells[pick];
        cells[pick] = cells[k];
        cells[k] = start;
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
        const float reach = fmaxf(here * 0.5f, s * 0.5f);
        // The most cells its fill can take: the cell centres within `reach` (a disc or ball of radius reach / s cells,
        // plus one cell of slack for the lattice). Below MATTER_MIN_BODY_CELLS it can only become particles.
        const float r = reach / s;
        const float most = flat ? (PI * (r + 1.0f) * (r + 1.0f))
                                : (4.18879020f * (r + 1.0f) * (r + 1.0f) * (r + 1.0f));
        if (most < (float)MATTER_MIN_BODY_CELLS && particles >= MATTER_MAX_PARTICLES)
        {
            continue; // Particles spent: this would-be particle is dust
        }
        // Flood-fill the fragment from its starting cell (squared distances: the same test without a root per cell).
        const float reach_squared = reach * reach;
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
                if (labels[next])
                {
                    continue;
                }
                const Vector3d offset = VectorDiff_3d(MatterBreak_CellCentre(grid, nx, ny, nz), seed_point);
                if (VectorDot_3d(offset, offset) <= reach_squared)
                {
                    labels[next] = fragments;
                    queue[tail++] = next;
                }
            }
        }
        // What it will become (as SplitRegions decides): an object while there is room, else particles.
        if (tail >= MATTER_MIN_BODY_CELLS && bodies < body_room)
        {
            bodies++;
        }
        else
        {
            particles += tail;
        }
    }
    return fragments;
}

// Cut the removed matter `taken` into fragments for a break centred on `centre` with `radius`, by the substance and
// `severity` (world/matter_body3d.h), labelled in `labels` (one per cell, 0 for dust); returns how many. At most
// `body_room` of them can become objects (FragmentCells stops once that and the particles are spent; the rest is dust).
// Without scratch memory the matter's connected clumps are the fragments.
static int FragmentRemoved(const MatterGrid *taken, const Substance *substance, Vector3d centre, float radius,
                           float severity, unsigned int seed, int body_room, int *labels)
{
    const int cell_count = MatterGrid_CellCount(taken);
    int *cells = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int));
    int *queue = cells ? (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)) : NULL;
    int count = 0;
    if (queue)
    {
        const float size = MATTER_FRAGMENT_SIZE * (0.25f + (1.5f * substance->cohesion)) *
                           (1.25f - substance->brittleness) / (1.0f + fmaxf(severity, 0.0f));
        count = FragmentCells(taken, centre, radius, size, substance->variation, seed, body_room, labels, cells, queue);
    }
    else
    {
        count = MatterGrid_LabelIslands(taken, labels);
    }
    if (queue)
    {
        Deallocate((void **)&queue, (size_t)cell_count * sizeof(int));
    }
    if (cells)
    {
        Deallocate((void **)&cells, (size_t)cell_count * sizeof(int));
    }
    return count;
}

// ---- Survivor connectivity ------------------------------------------------------------------------------------------
// Removing cells can only split the survivors through the hole: every piece cut off must touch a removed cell. So the
// survivors touching the hole (the SEEDS) decide it. The seeds are grouped through each other (GroupSeeds: the hole's
// lining, usually a few sheets and some chips); one group means nothing was cut off. Otherwise the groups flood outwards
// through the grid together (SettleByFloods): groups whose fronts meet are one part, a part whose front runs out is cut
// off, and the flood stops once a single part is still growing. A chip or slab so costs about its own size, and sheets
// of one lining meet within a layer or two. Only when the floods cannot run does a full labelling of the grid decide.

// Mark in `seeds` (one byte per cell of `seed_box`, the work box grown by one) every surviving matter cell with a face
// neighbour in `removed` (the work box's marks). Found from the removed cells' neighbours, so the cost follows the hit,
// not the box's matter. Returns the count.
static int MarkSeeds(const MatterGrid *grid, const CellBox *work, const unsigned char *removed, const CellBox *seed_box,
                     unsigned char *seeds)
{
    int count = 0;
    for (int z = work->lo[2]; z <= work->hi[2]; z++)
    {
        for (int y = work->lo[1]; y <= work->hi[1]; y++)
        {
            for (int x = work->lo[0]; x <= work->hi[0]; x++)
            {
                if (!removed[BoxIndex(work, x, y, z)])
                {
                    continue;
                }
                for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
                {
                    // A neighbour still holding matter (removed cells have already left the grid) is a seed.
                    const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
                    if (!MatterGrid_IsSolid(grid, nx, ny, nz))
                    {
                        continue;
                    }
                    unsigned char *mark = &seeds[BoxIndex(seed_box, nx, ny, nz)];
                    if (*mark == 0)
                    {
                        *mark = 1;
                        count++;
                    }
                }
            }
        }
    }
    return count;
}

// Label the seeds (marked in `seeds`, one byte per cell of `seed_box`) into their face-connected groups through the
// seeds alone, 1 .. n in `labels` (one per cell of `seed_box`, zeroed; 0 for a cell that is no seed), and return n, or
// -1 when memory runs out. A crater's lining is usually a few large sheets and some chips; each becomes one group.
static int GroupSeeds(const CellBox *seed_box, const unsigned char *seeds, int seed_count, int *labels)
{
    int *queue = (int *)TryAllocateBytes((size_t)seed_count * sizeof(int)); // Seed-box indices, one per seed at most
    if (!queue)
    {
        return -1;
    }
    const int cell_count = BoxCellCount(seed_box);
    int groups = 0;
    for (int start = 0; start < cell_count; start++)
    {
        if (!seeds[start] || labels[start])
        {
            continue;
        }
        // A new group: fill it across neighbouring seeds.
        labels[start] = ++groups;
        queue[0] = start;
        int head = 0, tail = 1;
        while (head < tail)
        {
            const int index = queue[head++];
            const int x = seed_box->lo[0] + (index % seed_box->dim[0]);
            const int y = seed_box->lo[1] + ((index / seed_box->dim[0]) % seed_box->dim[1]);
            const int z = seed_box->lo[2] + (index / (seed_box->dim[0] * seed_box->dim[1]));
            for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
            {
                const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
                if (!BoxContains(seed_box, nx, ny, nz))
                {
                    continue;
                }
                const int next = BoxIndex(seed_box, nx, ny, nz);
                if (seeds[next] && !labels[next])
                {
                    labels[next] = groups;
                    queue[tail++] = next;
                }
            }
        }
    }
    Deallocate((void **)&queue, (size_t)seed_count * sizeof(int));
    return groups;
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

// The root of group `g` in the union-find forest `parent` (path halving: each step points a group at its grandparent,
// so later finds are shorter).
static int FloodRoot(int *parent, int g)
{
    while (parent[g] != g)
    {
        parent[g] = parent[parent[g]];
        g = parent[g];
    }
    return g;
}

// The survivors may have split: `group_count` groups of matter cells (the seed groups, GroupSeeds: labelled 1 ..
// group_count in `labels`, one per cell of the box `near`) may or may not join through the matter beyond them. Instead
// of labelling the whole grid, every group floods outwards through the grid AT ONCE, from one shared breadth-first queue
// seeded with all their cells, so the fronts
// advance together, a layer of cells at a time. Fronts that meet are the same part (their groups are joined, union-find).
// A part whose front runs out (no queued cell left) has been fully found and is cut off from the rest; that happens as
// soon as its last layer is reached, so a chip or slab costs about its own size, not the grid's. The flood stops when at
// most one part is still growing: that part stays (it is the rest of the object, at least as large as any part found
// whole), every finished part is cut out through a copy of their box (SplitRegions) and leaves the grid. When every
// part finishes, the largest stays. Returns 1 when settled, 0 when it cannot run (too many groups for its 16-bit
// owners: the whole grid must decide), -1 when memory runs out.
static int SettleByFloods(MatterGrid *grid, const CellBox *near, const int *labels, int group_count,
                          const MatterBreakSink *sink)
{
    if (group_count >= 0xFFFF)
    {
        return 0;
    }
    const int cell_count = MatterGrid_CellCount(grid);
    const int groups = group_count + 1; // Index 0 unused (no owner)
    // Per grid cell, the group that claimed it (0: none yet). Zeroed by the allocation; only touched where the flood goes.
    uint16_t *owner = (uint16_t *)TryAllocateBytes((size_t)cell_count * sizeof(uint16_t));
    int *queue = owner ? (int *)TryAllocateBytes((size_t)cell_count * sizeof(int)) : NULL;
    // Per group: its union-find parent, its queued cells not yet spread (summed at the root), its cell count and its
    // box (both kept at the root).
    int *parent = queue ? (int *)TryAllocateBytes((size_t)groups * sizeof(int)) : NULL;
    int *pending = parent ? (int *)TryAllocateBytes((size_t)groups * sizeof(int)) : NULL;
    int *size = pending ? (int *)TryAllocateBytes((size_t)groups * sizeof(int)) : NULL;
    CellBox *bounds = size ? (CellBox *)TryAllocateBytes((size_t)groups * sizeof(CellBox)) : NULL;
    int result = -1;
    if (!bounds)
    {
        goto done;
    }
    for (int g = 1; g < groups; g++)
    {
        parent[g] = g;
        bounds[g] = (CellBox){.lo = {INT32_MAX, INT32_MAX, INT32_MAX}, .hi = {-1, -1, -1}};
    }
    // Seed the queue with every labelled cell of the box, each owned by its group.
    int tail = 0;
    for (int z = near->lo[2]; z <= near->hi[2]; z++)
    {
        for (int y = near->lo[1]; y <= near->hi[1]; y++)
        {
            for (int x = near->lo[0]; x <= near->hi[0]; x++)
            {
                const int g = labels[BoxIndex(near, x, y, z)];
                if (g > 0)
                {
                    const int index = MatterGrid_Index(grid, x, y, z);
                    owner[index] = (uint16_t)g;
                    queue[tail++] = index;
                    pending[g]++;
                    size[g]++;
                    const int c[3] = {x, y, z};
                    for (int a = 0; a < 3; a++)
                    {
                        bounds[g].lo[a] = (c[a] < bounds[g].lo[a]) ? c[a] : bounds[g].lo[a];
                        bounds[g].hi[a] = (c[a] > bounds[g].hi[a]) ? c[a] : bounds[g].hi[a];
                    }
                }
            }
        }
    }
    // Spread until at most one part is still growing. `growing` counts the roots with queued cells.
    int growing = group_count;
    int head = 0;
    while (head < tail && growing > 1)
    {
        const int index = queue[head++];
        const int g = FloodRoot(parent, owner[index]);
        int x, y, z;
        CellCoords(grid, index, &x, &y, &z);
        for (int d = 0; d < MATTER_FACE_DIRECTIONS; d++)
        {
            const int nx = x + kFaceStep[d][0], ny = y + kFaceStep[d][1], nz = z + kFaceStep[d][2];
            if (!MatterGrid_IsSolid(grid, nx, ny, nz))
            {
                continue;
            }
            const int next = MatterGrid_Index(grid, nx, ny, nz);
            if (owner[next] == 0)
            {
                // Unclaimed: the part grows into it.
                owner[next] = (uint16_t)g;
                queue[tail++] = next;
                pending[g]++;
                size[g]++;
                const int c[3] = {nx, ny, nz};
                for (int a = 0; a < 3; a++)
                {
                    bounds[g].lo[a] = (c[a] < bounds[g].lo[a]) ? c[a] : bounds[g].lo[a];
                    bounds[g].hi[a] = (c[a] > bounds[g].hi[a]) ? c[a] : bounds[g].hi[a];
                }
                continue;
            }
            const int other = FloodRoot(parent, owner[next]);
            if (other != g)
            {
                // Two fronts meet: one part. Both were growing (a finished part has no unclaimed neighbour left, so no
                // front can reach it), so one fewer part grows. Its totals move to the surviving root.
                parent[other] = g;
                pending[g] += pending[other];
                size[g] += size[other];
                for (int a = 0; a < 3; a++)
                {
                    bounds[g].lo[a] = (bounds[other].lo[a] < bounds[g].lo[a]) ? bounds[other].lo[a] : bounds[g].lo[a];
                    bounds[g].hi[a] = (bounds[other].hi[a] > bounds[g].hi[a]) ? bounds[other].hi[a] : bounds[g].hi[a];
                }
                growing--;
            }
        }
        // This cell has spread; a part with nothing left queued is complete.
        if (--pending[g] == 0)
        {
            growing--;
        }
    }
    // The part that stays: the one still growing, else (all complete) the largest.
    int keep = 0;
    for (int g = 1; g < groups; g++)
    {
        if (parent[g] == g && (keep == 0 || (pending[g] > 0 && pending[keep] == 0) ||
                               ((pending[g] > 0) == (pending[keep] > 0) && size[g] > size[keep])))
        {
            keep = g;
        }
    }
    // The parts cut off: the complete roots other than the kept one, numbered 1 .. cut_count (reusing `size` as each
    // root's new number), and the box round them all.
    int cut_count = 0;
    CellBox cut_box = {.lo = {INT32_MAX, INT32_MAX, INT32_MAX}, .hi = {-1, -1, -1}};
    for (int g = 1; g < groups; g++)
    {
        const bool cut = parent[g] == g && g != keep && pending[g] == 0;
        size[g] = cut ? ++cut_count : 0;
        for (int a = 0; cut && a < 3; a++)
        {
            cut_box.lo[a] = (bounds[g].lo[a] < cut_box.lo[a]) ? bounds[g].lo[a] : cut_box.lo[a];
            cut_box.hi[a] = (bounds[g].hi[a] > cut_box.hi[a]) ? bounds[g].hi[a] : cut_box.hi[a];
        }
    }
    result = 1;
    if (cut_count == 0)
    {
        goto done; // One part after all (the groups joined beyond the box): nothing is cut
    }
    for (int a = 0; a < 3; a++)
    {
        cut_box.dim[a] = cut_box.hi[a] - cut_box.lo[a] + 1;
    }
    // The cut parts as a grid of their own on the parent's lattice, labelled by part, leaving the
    // parent. Their cells are exactly the queued ones (every claimed cell was queued once) of a cut root.
    const int cut_cells = BoxCellCount(&cut_box);
    int *cut_labels = (int *)TryAllocateBytes((size_t)cut_cells * sizeof(int));
    const float s = grid->cell_size;
    const Vector3d origin = {grid->origin.x + (s * (float)cut_box.lo[0]), grid->origin.y + (s * (float)cut_box.lo[1]),
                             grid->origin.z + (s * (float)cut_box.lo[2])};
    const MatterGridId cut_id =
        cut_labels ? MatterGrid_Create(cut_box.dim[0], cut_box.dim[1], cut_box.dim[2], s, origin) : MATTER_NO_GRID;
    MatterGrid *cut = MatterGrid_Get(cut_id);
    if (!cut)
    {
        if (cut_labels)
        {
            Deallocate((void **)&cut_labels, (size_t)cut_cells * sizeof(int));
        }
        result = -1;
        goto done;
    }
    for (int k = 0; k < tail; k++)
    {
        const int index = queue[k];
        const int part = size[FloodRoot(parent, owner[index])];
        if (part == 0)
        {
            continue; // Of the part that stays
        }
        int x, y, z;
        CellCoords(grid, index, &x, &y, &z);
        MatterGrid_SetMaterial(cut, x - cut_box.lo[0], y - cut_box.lo[1], z - cut_box.lo[2], MatterGrid_MaterialAt(grid, x, y, z));
        cut_labels[BoxIndex(&cut_box, x, y, z)] = part;
        MatterGrid_Set(grid, x, y, z, false);
    }
    SplitRegions(cut, cut_labels, cut_count, false, 0.0f, 0, sink, NULL, NULL);
    MatterGrid_Release(cut_id);
    Deallocate((void **)&cut_labels, (size_t)cut_cells * sizeof(int));
done:
    if (bounds)
    {
        Deallocate((void **)&bounds, (size_t)groups * sizeof(CellBox));
    }
    if (size)
    {
        Deallocate((void **)&size, (size_t)groups * sizeof(int));
    }
    if (pending)
    {
        Deallocate((void **)&pending, (size_t)groups * sizeof(int));
    }
    if (parent)
    {
        Deallocate((void **)&parent, (size_t)groups * sizeof(int));
    }
    if (queue)
    {
        Deallocate((void **)&queue, (size_t)cell_count * sizeof(int));
    }
    if (owner)
    {
        Deallocate((void **)&owner, (size_t)cell_count * sizeof(uint16_t));
    }
    return result;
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
        lo[a] = (int)floorf(ClampFloat(cell - 2.0f, 0.0f, (float)dims[a]));
        hi[a] = (int)floorf(ClampFloat(cell + 2.0f, -1.0f, (float)(dims[a] - 1)));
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
    float reach_factor[MATTER_GRID_MAX_MATERIAL + 1] = {0.0f}; // As limits: indexed by a cell's material
    float widest = 0.0f, brittleness = 0.0f;
    for (int material = 1; material <= MATTER_GRID_MAX_MATERIAL; material++)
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
    // The survivors: a split is only possible when two or more seeds exist that do not form one group through each
    // other; then the seed groups' floods settle it. Without memory for that, or when the floods cannot run, the full
    // labelling decides.
    if (grid->solid_count > 0 && !sink->anchored) // Terrain keeps what is left where it is
    {
        const CellBox seed_box = GrowBox(&work, 1, grid);
        const int seed_cells = BoxCellCount(&seed_box);
        unsigned char *seeds = (unsigned char *)TryAllocateBytes((size_t)seed_cells); // Zeroed: no seeds yet
        int *groups = seeds ? (int *)TryAllocateBytes((size_t)seed_cells * sizeof(int)) : NULL; // Zeroed: no group
        int connected = -1;
        if (groups)
        {
            const int seed_count = MarkSeeds(grid, &work, removed, &seed_box, seeds);
            const int group_count = (seed_count > 1) ? GroupSeeds(&seed_box, seeds, seed_count, groups) : 1;
            if (group_count == 1 || group_count == 0)
            {
                connected = 1; // One lining (or none): nothing was cut off
            }
            else if (group_count > 1)
            {
                connected = (SettleByFloods(grid, &seed_box, groups, group_count, sink) == 1) ? 1 : -1;
            }
        }
        if (groups)
        {
            Deallocate((void **)&groups, (size_t)seed_cells * sizeof(int));
        }
        if (seeds)
        {
            Deallocate((void **)&seeds, (size_t)seed_cells);
        }
        if (connected != 1)
        {
            SplitSurvivors(grid, sink);
        }
    }
    Deallocate((void **)&removed, (size_t)work_count);
    // The removed matter, cut into fragments now, or later when the sink takes it over (its debris and particles are
    // only looks: the parent is already right).
    const MatterFragmentJob job = {.substance = *substance, .centre = centre, .radius = radius, .severity = severity,
                                   .kick = kick, .seed = seed, .max_debris = max_debris};
    if (!sink->defer || !sink->defer(sink->context, taken_id, &job))
    {
        MatterBreak_Fragment(taken_id, &job, sink, debris_ids, debris_count);
    }
    return removed_count;
}

void MatterBreak_Fragment(MatterGridId taken_id, const MatterFragmentJob *job, const MatterBreakSink *sink,
                          EntityId *debris_ids, int *debris_count)
{
    const MatterGrid *taken = MatterGrid_Get(taken_id);
    if (!taken || !job || !sink)
    {
        MatterGrid_Release(taken_id);
        return;
    }
    // Cut into fragments (fine near the hit, coarse further out, by the substance and the severity).
    const int taken_count = MatterGrid_CellCount(taken);
    int *labels = (int *)TryAllocateBytes((size_t)taken_count * sizeof(int));
    if (labels)
    {
        // Objects the break may still make (SplitRegions' limit): its debris budget, or no limit without one.
        const int body_room = debris_ids ? (job->max_debris - *debris_count) : INT_MAX;
        const int fragment_count = FragmentRemoved(taken, &job->substance, job->centre, job->radius, job->severity,
                                                   job->seed, body_room, labels);
        if (fragment_count > 0)
        {
            SplitRegions(taken, labels, fragment_count, false, job->kick, job->max_debris, sink, debris_ids, debris_count);
        }
        Deallocate((void **)&labels, (size_t)taken_count * sizeof(int));
    }
    else
    {
        LOG_WARN("MATTER: out of memory splitting an object; the removed matter vanishes\n");
    }
    MatterGrid_Release(taken_id);
}

// The cells of the matter object `id` that a break left it, to be trimmed and rebuilt from; NULL when it is gone since.
MatterGrid *MatterBreak_GridToSettle(EntityId id)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    return (grid && grid->solid_count > 0) ? grid : NULL; // Broken to nothing: it waits for its deletion instead
}

// Take the matter off object `id` once it is baked to pieces: remove its component and release its grid.
void MatterBreak_DropMatter(EntityId id)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(id); // Read before the removal moves the component store
    if (!matter)
    {
        return;
    }
    const MatterGridId grid = matter->grid;
    EntityRegistry_RemoveMatter(id);
    MatterGrid_Release(grid);
}

// First step of a cell-size change: `replacement` becomes the component's grid; the grid it replaced is returned.
MatterGridId MatterBreak_SwapGrid(MatterComponent *matter, MatterGridId replacement)
{
    const MatterGridId previous = matter->grid;
    matter->grid = replacement;
    return previous;
}

// Last step of a cell-size change: keep the replacement when the object rebuilt from it, else put the previous grid back.
bool MatterBreak_FinishSwap(MatterComponent *matter, MatterGridId previous, MatterGridId replacement, bool rebuilt)
{
    if (!rebuilt)
    {
        matter->grid = previous;
        MatterGrid_Release(replacement);
        return false;
    }
    MatterGrid_Release(previous);
    return true;
}