/**********************************************************************************************
*
MATTER BODY MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_body.h"
#include <math.h>
#include "common/log.h"
#include "entities/entity_registry.h" // The matter and mesh components
#include "memory/cmemory.h"           // TryAllocateBytes / Deallocate (the removal's scratch arrays)
#include "world/world.h"              // World2d (the world3d that holds the debris)
#include "world/world3d.h"            // World3d_BodyOfId, World3d_ApplyAttachedComponents

// Tolerance when a length divided by a cell size is rounded up to whole cells (as matter_grid.c).
#define MATTER_CEIL_TOLERANCE 1e-3f

bool MatterBody_Rebuild(Body3d *body)
{
    if (!body || body->id == INVALID_ENTITY_ID)
    {
        return false;
    }
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || grid->solid_count <= 0)
    {
        return false;
    }
    // The body's own settings again, with the collider from the cells and the mass from the matter (a body of mass 0
    // stays static; the mass is derived, not edited).
    Body3dParams params = Body3d_ParamsOf(body);
    params.piece_count = MatterGrid_BuildPieces(grid, params.pieces, NULL);
    if (params.piece_count == 0)
    {
        return false;
    }
    if (params.mass > 0.0f)
    {
        const float volume = (float)grid->solid_count * grid->cell_size * grid->cell_size * grid->cell_size;
        params.mass = matter->substance.density * volume;
    }
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    // The pieces were measured again from the new centre of mass: the grid's origin (from the old one) moves with it.
    grid->origin = VectorDiff_3d(grid->origin, Body3d_CentreShift(&params, &made));
    made.id = body->id;
    World3d_ApplyAttachedComponents(&made); // Its components shape it again as they did (a locked portal stays held)
    *body = made;                           // Awake (Body3d_Make makes an awake body)
    return true;
}

bool MatterBody_Convert(EntityId id, float cell_size)
{
    Body3d *body = World3d_BodyOfId(id, NULL);
    if (!body || EntityRegistry_GetMatter(id) || !isfinite(cell_size) || cell_size < MATTER_MIN_CELL_SIZE ||
        cell_size > MATTER_MAX_CELL_SIZE)
    {
        return false;
    }
    // The lattice: from the minimum corner of the pieces' bounds, whole cells to cover them.
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    const int dim_x = (int)fmaxf(1.0f, ceilf((high.x - low.x) / cell_size - MATTER_CEIL_TOLERANCE));
    const int dim_y = (int)fmaxf(1.0f, ceilf((high.y - low.y) / cell_size - MATTER_CEIL_TOLERANCE));
    const int dim_z = (int)fmaxf(1.0f, ceilf((high.z - low.z) / cell_size - MATTER_CEIL_TOLERANCE));
    if ((long long)dim_x * dim_y * dim_z > MATTER_MAX_CELLS)
    {
        LOG_WARN("MATTER: %d x %d x %d cells at size %.3f is over the limit of %d; choose a larger cell size\n", dim_x,
                 dim_y, dim_z, cell_size, MATTER_MAX_CELLS);
        return false;
    }
    const MatterGridId grid_id = MatterGrid_Create(dim_x, dim_y, dim_z, cell_size, low);
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return false;
    }
    // A cell holds matter when its centre is inside any piece.
    for (int z = 0; z < dim_z; z++)
    {
        for (int y = 0; y < dim_y; y++)
        {
            for (int x = 0; x < dim_x; x++)
            {
                const Vector3d centre = {low.x + cell_size * ((float)x + 0.5f), low.y + cell_size * ((float)y + 0.5f),
                                         low.z + cell_size * ((float)z + 0.5f)};
                for (int p = 0; p < body->piece_count; p++)
                {
                    if (Body3d_PieceContains(&body->pieces[p], centre))
                    {
                        MatterGrid_Set(grid, x, y, z, true);
                        break;
                    }
                }
            }
        }
    }
    // The substance: the default, with the density that keeps the body's mass (a static body keeps the default).
    MatterComponent matter = {.grid = grid_id, .substance = Substance_Default()};
    if (grid->solid_count > 0 && body->mass > 0.0f)
    {
        matter.substance.density = body->mass / ((float)grid->solid_count * cell_size * cell_size * cell_size);
    }
    // The cells are the body's look, so a mesh goes (kept to put back if the conversion fails below).
    MeshComponent *mesh = EntityRegistry_GetMesh(id);
    const bool had_mesh = (mesh != NULL);
    const MeshComponent saved_mesh = had_mesh ? *mesh : (MeshComponent){0};
    if (had_mesh)
    {
        EntityRegistry_RemoveMesh(id);
    }
    if (grid->solid_count > 0 && Substance_IsValid(&matter.substance) && EntityRegistry_AttachMatter(id, &matter))
    {
        if (MatterBody_Rebuild(body))
        {
            if (had_mesh)
            {
                LOG_WARN("MATTER: the mesh of body %d was removed (a matter body is drawn from its cells)\n", id);
            }
            return true;
        }
        EntityRegistry_RemoveMatter(id);
    }
    // Refused: nothing changed.
    MatterGrid_Release(grid_id);
    if (had_mesh)
    {
        EntityRegistry_AttachMesh(id, &saved_mesh);
    }
    return false;
}

bool MatterBody_BakeToPieces(EntityId id)
{
    const MatterComponent *matter = World3d_BodyOfId(id, NULL) ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return false;
    }
    // The derived pieces already are the body's pieces and stay. The grid had one owner, so it is freed now.
    const MatterGridId grid = matter->grid;
    EntityRegistry_RemoveMatter(id);
    MatterGrid_Release(grid);
    return true;
}

bool MatterBody_SetCellSize(EntityId id, float cell_size)
{
    Body3d *body = World3d_BodyOfId(id, NULL);
    MatterComponent *matter = body ? EntityRegistry_GetMatter(id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    if (cell_size == grid->cell_size)
    {
        return true; // Already that size
    }
    const MatterGridId resampled = MatterGrid_Resample(grid, cell_size);
    if (resampled == MATTER_NO_GRID)
    {
        return false;
    }
    // The new grid replaces the old in the component and the body is rebuilt; a refused rebuild puts the old one back.
    const MatterGridId previous = matter->grid;
    matter->grid = resampled;
    if (!MatterBody_Rebuild(body))
    {
        matter->grid = previous;
        MatterGrid_Release(resampled);
        return false;
    }
    MatterGrid_Release(previous);
    return true;
}

// ---- Destruction ---------------------------------------------------------------------------------------------------
// The face directions of a cell, in the order of MatterFace.direction (+x, -x, +y, -y, +z, -z).
static const int kFaceStep[MATTER_FACE_DIRECTIONS][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
// What SplitRegions decides for each group of cells (stored over the group's cell count once that has been used).
#define REGION_KEEP 0       // Stays in the parent body
#define REGION_PARTICLES -1 // Becomes particles
#define REGION_BODY -2      // Becomes a new body
// The smallest number of cells that make a body of their own; fewer fly off as particles.
#define MATTER_MIN_BODY_CELLS 4
// A number in [0, 1) that depends only on `index` and `salt` (an integer hash). It roughens the edge of a removal and
// scatters particles without a random generator, so replaying a scene gives the same break.
static float CellHash(int index, unsigned int salt)
{
    unsigned int x = ((unsigned int)index * 2654435761u) + (salt * 0x9E3779B9u);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return (float)(x >> 8) / 16777216.0f; // The top 24 bits fit a float exactly
}
// The body-axes position of the centre of cell (x, y, z).
static Vector3d CellCentre(const MatterGrid *grid, int x, int y, int z)
{
    return (Vector3d){grid->origin.x + (((float)x + 0.5f) * grid->cell_size),
                      grid->origin.y + (((float)y + 0.5f) * grid->cell_size),
                      grid->origin.z + (((float)z + 0.5f) * grid->cell_size)};
}
// A body-axes point as a world-local one (the body's orientation, then its position).
static Vector3d BodyToWorld(const Body3d *body, Vector3d local)
{
    return VectorSum_3d(body->position, Quaternion_RotateVector(body->orientation, local));
}
// The mean of the centres of the grid's matter cells, in the body axes (its centre when the grid holds no matter).
static Vector3d GridCentroid(const MatterGrid *grid)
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
                    sum = VectorSum_3d(sum, CellCentre(grid, x, y, z));
                    count++;
                }
            }
        }
    }
    return count > 0 ? VectorScale_3d(sum, 1.0f / (float)count) : CellCentre(grid, grid->dim_x / 2, grid->dim_y / 2, grid->dim_z / 2);
}
// Mark in `removed` (one byte per cell, 1 = hit) every matter cell whose centre lies within the radius of `centre`
// (body axes). The edge is roughened: a cell goes when its distance is below radius * (1 + jaggedness * brittleness *
// (hash - 0.5)), so brittle matter breaks raggedly and the same cell always decides the same way. Returns the count.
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
                const float distance = VectorMagnitude_3d(VectorDiff_3d(CellCentre(grid, x, y, z), centre));
                const float edge = radius * (1.0f + (MATTER_JAGGEDNESS * substance->brittleness * (CellHash(index, 0) - 0.5f)));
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
// Make one cell of the parent body (grid cell `index` at (x, y, z)) a particle: at the cell's world position, moving with
// the body there, plus a push along `outward` and a deterministic scatter, both scaled by `kick` (no push for 0).
static void EmitParticle(MatterWorld3d *matter, const Body3d *parent, const MatterGrid *grid, int x, int y, int z,
                         Vector3d outward, float kick)
{
    const int index = MatterGrid_Index(grid, x, y, z);
    MatterParticle particle = {0};
    particle.position = BodyToWorld(parent, CellCentre(grid, x, y, z));
    const Vector3d scatter = {CellHash(index, 1) - 0.5f, CellHash(index, 2) - 0.5f, CellHash(index, 3) - 0.5f};
    const Vector3d push = VectorScale_3d(outward, kick * (0.5f + CellHash(index, 4)));
    particle.velocity = VectorSum_3d(Body3d_PointVelocity(parent, particle.position),
                                     VectorSum_3d(push, VectorScale_3d(scatter, kick)));
    particle.life = MATTER_PARTICLE_LIFE;
    particle.half_size = grid->cell_size * 0.5f;
    particle.colour = parent->fill_colour;
    MatterDebris_PushParticle(matter, &particle);
}
// Make a new matter body of the cells of grid `grid_id` (in the parent's body axes, as MatterGrid_Extract leaves them),
// which it takes over. It copies the parent's pose, colours, flags (STATIC and PINNED cleared, so a piece cut from an
// anchored body falls), friction and the rest, and the substance and `look` (the parent's MaterialComponent, or NULL). It
// moves as the parent does at its own centre, plus `extra_velocity`. The collider and mass come from MatterBody_Rebuild.
// Returns the new id, or INVALID_ENTITY_ID (the grid still the caller's, nothing added) on failure. The world's bodies
// grow, so Body3d pointers into it are stale afterwards.
static EntityId SpawnFromCells(struct World2d *world, const Body3d *parent, const Substance *substance,
                               const MaterialComponent *look, MatterGridId grid_id, Vector3d extra_velocity)
{
    const MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return INVALID_ENTITY_ID;
    }
    // A stand-in collider (the parent's first piece) and mass: the rebuild below replaces both from the cells. The
    // position stays the parent's, which is the frame the grid's origin is measured from.
    Body3dParams params = Body3d_ParamsOf(parent);
    params.piece_count = 1;
    params.pieces[0] = parent->pieces[0];
    if (params.mass <= 0.0f)
    {
        params.mass = 1.0f; // A mass-0 parent was static; the piece is dynamic, and the rebuild derives its mass
    }
    params.flags.constraints &= ~(ENTITY_CONSTRAINT_STATIC | ENTITY_CONSTRAINT_PINNED);
    params.linear_velocity = VectorSum_3d(Body3d_PointVelocity(parent, BodyToWorld(parent, GridCentroid(grid))), extra_velocity);
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return INVALID_ENTITY_ID;
    }
    made.position = parent->position; // MakeInPlace moved it to the stand-in's centre of mass
    const EntityId id = World3d_SpawnBody(world, &made);
    if (id == INVALID_ENTITY_ID)
    {
        return INVALID_ENTITY_ID;
    }
    const MatterComponent component = {.grid = grid_id, .substance = *substance};
    Body3d *body = World3d_BodyOfId(id, NULL);
    if (!body || !EntityRegistry_AttachMatter(id, &component) || !MatterBody_Rebuild(body))
    {
        World3d_RemoveBody(id);
        return INVALID_ENTITY_ID;
    }
    if (look)
    {
        EntityRegistry_AttachMaterial(id, look); // Its look is the parent's; a refusal leaves the body plain
    }
    return id;
}
// Deal with every group of cells of `source` that is not kept in the parent. `labels` are the 6-connected groups
// 1 .. label_count from MatterGrid_LabelIslands (labels[index] 0 for an empty cell). With `keep_largest` the biggest group
// is the one that stays (its number is returned; nothing is done to it); otherwise every group is dealt with and 0 is
// returned. A group of fewer than MATTER_MIN_BODY_CELLS cells (or any group once `debris_ids`, when given, holds
// MATTER_MAX_DEBRIS_BODIES) becomes particles; a larger one becomes a new matter body (SpawnFromCells), whose id is added
// to `debris_ids` when that is not NULL. Matter pushed with `kick` flies along `outward`; a spawn that fails falls back to
// particles. The caller removes the groups from the parent's grid.
static int SplitRegions(struct World2d *world, const Body3d *parent, const Substance *substance, const MaterialComponent *look,
                        const MatterGrid *source, const int *labels, int label_count, bool keep_largest, Vector3d outward,
                        float kick, EntityId *debris_ids, int *debris_count)
{
    const int cell_count = MatterGrid_CellCount(source);
    int *decision = (int *)TryAllocateBytes((size_t)(label_count + 1) * sizeof(int)); // Cell count, then the decision
    if (!decision)
    {
        LOG_WARN("MATTER: out of memory splitting a body; its pieces stay together\n");
        return keep_largest ? -1 : 0;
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
    // Decide each group: stays, particles, or a body (a body only while the debris ring can be told of it).
    int reserved = 0;
    for (int label = 1; label <= label_count; label++)
    {
        if (label == keep)
        {
            decision[label] = REGION_KEEP;
        }
        else if (decision[label] >= MATTER_MIN_BODY_CELLS && (!debris_ids || *debris_count + reserved < MATTER_MAX_DEBRIS_BODIES))
        {
            decision[label] = REGION_BODY;
            reserved++;
        }
        else
        {
            decision[label] = REGION_PARTICLES;
        }
    }
    // Bodies first (a failure turns that group into particles), then every particle group in one pass over the cells.
    for (int label = 1; label <= label_count; label++)
    {
        if (decision[label] != REGION_BODY)
        {
            continue;
        }
        const MatterGridId extracted = MatterGrid_Extract(source, labels, label);
        const MatterGrid *extracted_grid = MatterGrid_Get(extracted);
        EntityId id = INVALID_ENTITY_ID;
        if (extracted_grid)
        {
            id = SpawnFromCells(world, parent, substance, look, extracted, VectorScale_3d(outward, kick));
        }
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
    MatterWorld3d *matter = &world->world3d->matter;
    for (int z = 0; z < source->dim_z; z++)
    {
        for (int y = 0; y < source->dim_y; y++)
        {
            for (int x = 0; x < source->dim_x; x++)
            {
                const int label = labels[MatterGrid_Index(source, x, y, z)];
                if (label > 0 && decision[label] == REGION_PARTICLES)
                {
                    EmitParticle(matter, parent, source, x, y, z, outward, kick);
                }
            }
        }
    }
    Deallocate((void **)&decision, (size_t)(label_count + 1) * sizeof(int));
    return keep;
}
// Whether the body `id` is the matter body of `world` (so a removal there is valid), with its cells and a copy of its
// substance. Fetched again each time, since adding or removing bodies moves the body array.
static bool FetchMatter(struct World2d *world, EntityId id, Body3d **out_body, MatterGrid **out_grid, Substance *out_substance)
{
    struct World2d *owner = NULL;
    Body3d *body = World3d_BodyOfId(id, &owner);
    const MatterComponent *matter = (body && owner == world) ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    *out_body = body;
    *out_grid = grid;
    *out_substance = matter->substance;
    return true;
}
int MatterBody_RemoveInRadius(struct World2d *world, EntityId id, Vector3d centre, float radius, Vector3d outward, float kick,
                              MatterBreakMode mode)
{
    Body3d *body;
    MatterGrid *grid;
    Substance substance;
    if (!world || !world->world3d || !(radius > 0.0f) || !isfinite(radius) || !isfinite(centre.x) || !isfinite(centre.y) ||
        !isfinite(centre.z) || !FetchMatter(world, id, &body, &grid, &substance))
    {
        return 0;
    }
    // The parent as it is before the break (its pose is the frame of the grid, until the rebuild at the end).
    const Body3d parent = *body;
    MaterialComponent look_copy;
    const MaterialComponent *registered_look = EntityRegistry_GetMaterial(id);
    const bool has_look = registered_look != NULL;
    if (has_look)
    {
        look_copy = *registered_look;
    }
    const MaterialComponent *look = has_look ? &look_copy : NULL;
    // Which cells go: the hit, then the loose ones.
    const int cell_count = MatterGrid_CellCount(grid);
    unsigned char *removed = (unsigned char *)TryAllocateBytes((size_t)cell_count);
    if (!removed)
    {
        return 0;
    }
    const Vector3d local_centre = Quaternion_RotateVector(Quaternion_Conjugate(parent.orientation),
                                                          VectorDiff_3d(centre, parent.position));
    int removed_count = MarkHitCells(grid, &substance, local_centre, radius, removed);
    if (removed_count == 0)
    {
        Deallocate((void **)&removed, (size_t)cell_count);
        return 0;
    }
    removed_count += MarkLooseCells(grid, substance.cohesion, removed);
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
    EntityId debris_ids[MATTER_MAX_DEBRIS_BODIES]; // Registered with the world's ring once the parent is settled
    int debris_count = 0;
    int *labels = (int *)TryAllocateBytes((size_t)cell_count * sizeof(int));
    // The survivors: the largest group stays the body, any other becomes a body or particles and leaves the grid.
    if (labels && grid->solid_count > 0)
    {
        const int island_count = MatterGrid_LabelIslands(grid, labels);
        if (island_count > 1)
        {
            const int keep = SplitRegions(world, &parent, &substance, look, grid, labels, island_count, true,
                                          outward, 0.0f, NULL, NULL);
            if (keep > 0)
            {
                for (int z = 0; z < grid->dim_z; z++)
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
    }
    // The removed matter. A blast pulverises it: every cell is a particle flying straight away from the centre (its own
    // direction from the blast to the cell). An impact groups it: a group of 1 to 3 cells is particles, a larger one a
    // debris body.
    if (mode == MATTER_BREAK_PULVERISE)
    {
        MatterWorld3d *matter = &world->world3d->matter;
        for (int z = 0; z < taken->dim_z; z++)
        {
            for (int y = 0; y < taken->dim_y; y++)
            {
                for (int x = 0; x < taken->dim_x; x++)
                {
                    if (taken->cells[MatterGrid_Index(taken, x, y, z)])
                    {
                        const Vector3d away = VectorDiff_3d(BodyToWorld(&parent, CellCentre(taken, x, y, z)), centre);
                        const float length = VectorMagnitude_3d(away);
                        EmitParticle(matter, &parent, taken, x, y, z,
                                     (length > 1e-5f) ? VectorScale_3d(away, 1.0f / length) : outward, kick);
                    }
                }
            }
        }
        if (labels)
        {
            Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
        }
    }
    else if (labels)
    {
        const int clump_count = MatterGrid_LabelIslands(taken, labels);
        if (clump_count > 0)
        {
            SplitRegions(world, &parent, &substance, look, taken, labels, clump_count, false, outward, kick, debris_ids,
                         &debris_count);
        }
        Deallocate((void **)&labels, (size_t)cell_count * sizeof(int));
    }
    else
    {
        LOG_WARN("MATTER: out of memory splitting a body; the removed matter vanishes\n");
    }
    MatterGrid_Release(taken_id);
    // The parent: fetched again (the world's bodies grew), shrunk to the cells it kept and rebuilt from them, or removed
    // when nothing is left.
    if (grid->solid_count <= 0)
    {
        World3d_RemoveBody(id);
    }
    else
    {
        MatterGrid_Trim(grid);
        Body3d *rebuilt = World3d_BodyOfId(id, NULL);
        if (!rebuilt || !MatterBody_Rebuild(rebuilt))
        {
            LOG_WARN("MATTER: body %d could not be rebuilt after a break\n", id);
        }
    }
    // Last, the debris bodies are entered in the ring (its oldest bodies are removed when it is full, which may renumber).
    for (int i = 0; i < debris_count; i++)
    {
        MatterDebris_PushBody(&world->world3d->matter, debris_ids[i]);
    }
    return removed_count;
}
