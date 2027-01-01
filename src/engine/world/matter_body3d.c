/**********************************************************************************************
*
MATTER BODY MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_body3d.h"
#include <math.h>
#include <stdlib.h> // qsort (the fragmentation's visiting order)
#include "common/log.h"
#include "entities/entity_registry.h" // The matter and mesh components
#include "memory/cmemory.h"           // TryAllocateBytes / Deallocate (the removal's scratch arrays)
#include "world/world.h"              // World (the base of the world3d that holds the debris)
#include "world/world3d.h"            // World3d_GetBody, World3d_ApplyAttachedComponents
#include "world/matter_break.h"       // MatterBreak_Apply: the break's rules, shared with 2D matter entities


// The index of the piece matter derived from the cells (role MATTER_HULL), or -1 when the body has none: it is not matter
// yet (a conversion, a debris stand-in, a loaded placeholder), so every piece it has is its own.
static int HullIndex(const Body3d *body)
{
    for (int p = 0; p < body->piece_count; p++)
    {
        if (body->pieces[p].role == PIECE_ROLE_MATTER_HULL)
        {
            return p;
        }
    }
    return -1;
}
// Remake `body` from its cells: its own settings again, with its pieces from the cells and the mass from the matter (a
// body of mass 0 stays static; the mass is derived, not edited). The cells' collider is the hull for a matter body (it
// collides by its cells), or, when `bake`, the pieces it keeps as an ordinary body (MatterGrid_BakePieces). Pieces the
// body has besides the derived hull are its own and are kept; the cells' collider goes after them. A body with no derived
// hull yet is not matter: its pieces are what the cells now stand for, so none are kept. False (the body unchanged) without
// matter, when the body cannot be made or when the pieces do not fit BODY3D_MAX_PIECES.
static bool RemakeFromCells(Body3d *body, bool bake)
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
    Body3dParams params = Body3d_ParamsOf(body);
    const int hull = HullIndex(body);
    int own[BODY3D_MAX_PIECES]; // The body's own pieces in `params` (they weigh in the mass below)
    int own_count = 0;
    if (!bake && hull >= 0 && MatterGrid_HullStillHolds(grid))
    {
        // INCREMENTAL: the break spared every cell the hull was taken from, so the hull is unchanged and the body keeps
        // its pieces (params already holds them, in the same body frame the grid's origin is measured in) instead of
        // scanning every cell for the hull again. Only the mass below follows the cells that went.
        for (int p = 0; p < params.piece_count; p++)
        {
            if (p != hull)
            {
                own[own_count++] = p;
            }
        }
    }
    else
    {
        // The body's own pieces stay (all of them but the derived hull, when there is one), the cells' collider after them.
        int kept = 0;
        for (int p = 0; hull >= 0 && p < body->piece_count; p++)
        {
            if (p != hull)
            {
                own[own_count] = kept;
                params.pieces[kept++] = body->pieces[p];
                own_count++;
            }
        }
        Body3dPiece cells[BODY3D_MAX_PIECES];
        const int count = bake ? MatterGrid_BakePieces(grid, cells) : (MatterGrid_HullPiece(grid, &cells[0]) ? 1 : 0);
        if (count == 0 || kept + count > BODY3D_MAX_PIECES)
        {
            return false;
        }
        for (int i = 0; i < count; i++)
        {
            params.pieces[kept + i] = cells[i];
        }
        params.piece_count = kept + count;
    }
    if (params.mass > 0.0f)
    {
        // Mass, centre of mass and inertia from the cells, each a cube of its own material's density, so a heavy core
        // or a light shell moves the centre and changes how the body turns.
        MatterMass cells;
        if (!Matter_MassProperties(grid, &matter->palette, &cells))
        {
            return false;
        }
        // The body's own pieces add their mass (each of the density of the palette material it names).
        Body3dMass total = {.mass = cells.mass, .centre = cells.centre, .inertia = cells.inertia};
        for (int i = 0; i < own_count; i++)
        {
            const Body3dPiece *piece = &params.pieces[own[i]];
            Body3dMass part;
            if (!Body3d_PieceMass(piece, MatterPalette_Substance(&matter->palette, piece->material)->density, &part))
            {
                return false;
            }
            total = Body3dMass_Add(&total, &part);
        }
        params.mass = total.mass;
        params.has_mass_properties = true;
        params.mass_centre = total.centre;
        params.mass_inertia = total.inertia;
    }
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    // The pieces were measured again from the new centre of mass: the grid's origin (from the old one) moves with it.
    const Vector3d shift = Body3d_CentreShift(&params, &made);
    grid->origin = VectorDiff_3d(grid->origin, shift);
    made.axes_shift = VectorSum_3d(body->axes_shift, shift);
    made.id = body->id;
    World3d_ApplyAttachedComponents(&made); // Its components shape it again as they did (a locked portal stays held)
    *body = made;                           // Awake (Body3d_Make makes an awake body)
    return true;
}

bool MatterBody3d_Rebuild(Body3d *body)
{
    return RemakeFromCells(body, false);
}

// MatterGrid_FromRegion's test: whether the cell centre (body axes) is inside any of the body's pieces.
static bool BodyContains(void *context, Vector3d centre)
{
    const Body3d *body = (const Body3d *)context;
    for (int p = 0; p < body->piece_count; p++)
    {
        if (Body3d_PieceContains(&body->pieces[p], centre))
        {
            return true;
        }
    }
    return false;
}

bool MatterBody3d_Convert(EntityId id, float cell_size)
{
    Body3d *body = World3d_GetBody(id, NULL);
    if (!body || EntityRegistry_GetMatter(id) || !isfinite(cell_size) || cell_size < MATTER_MIN_CELL_SIZE ||
        cell_size > MATTER_MAX_CELL_SIZE)
    {
        return false;
    }
    // The lattice from the minimum corner of the pieces' bounds; a cell holds matter when its centre is inside any piece.
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    const MatterGridId grid_id = MatterGrid_FromRegion(low, high, cell_size, false, BodyContains, body);
    MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return false;
    }
    // The body's own SUBSTANCE (if it has one) becomes material 1, its density replaced by the one that keeps the mass; the
    // component goes, as a matter body's palette holds its substances (kept to put back if the conversion fails below).
    const Substance *own = EntityRegistry_GetSubstance(id);
    const bool had_substance = (own != NULL);
    const Substance saved_substance = had_substance ? *own : Substance_Default();
    // The substance keeps the body's mass (a static body keeps the default density).
    MatterComponent matter = MatterComponent_ForGrid(grid_id, grid, body->mass, had_substance ? &saved_substance : NULL);
    // The cells are the body's look, so a mesh goes (kept to put back if the conversion fails below).
    MeshComponent *mesh = EntityRegistry_GetMesh(id);
    const bool had_mesh = (mesh != NULL);
    const MeshComponent saved_mesh = had_mesh ? *mesh : (MeshComponent){0};
    if (had_mesh)
    {
        EntityRegistry_RemoveMesh(id);
    }
    if (had_substance)
    {
        EntityRegistry_RemoveSubstance(id);
    }
    if (grid->solid_count > 0 && MatterPalette_IsValid(&matter.palette) && EntityRegistry_AttachMatter(id, &matter))
    {
        if (MatterBody3d_Rebuild(body))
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
    if (had_substance)
    {
        EntityRegistry_AttachSubstance(id, &saved_substance);
    }
    return false;
}

int MatterBody3d_PaintAt(EntityId id, Vector3d point, Vector3d direction, float radius_cells, float depth_cells,
                       int material, bool surface_only)
{
    Body3d *body = World3d_GetBody(id, NULL);
    const MatterComponent *matter = body ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid || material < 1 || material > matter->palette.count || !isfinite(point.x) || !isfinite(point.y) ||
        !isfinite(point.z) || !isfinite(direction.x) || !isfinite(direction.y) || !isfinite(direction.z))
    {
        return 0;
    }
    // The brush centre: `depth` cells on along the ray from the touched point, in the body's axes.
    const float length = VectorMagnitude_3d(direction);
    const Vector3d step = (length > 0.0f) ? VectorScale_3d(direction, grid->cell_size * fmaxf(depth_cells, 0.0f) / length)
                                          : ZERO_VECTOR_3D;
    const Vector3d centre = Quaternion_RotateVectorInverse(body->orientation, VectorDiff_3d(VectorSum_3d(point, step), body->position));
    const int changed = MatterGrid_PaintSphere(grid, centre, radius_cells * grid->cell_size, material, surface_only);
    if (changed > 0 && !MatterBody3d_Rebuild(body))
    {
        LOG_WARN("MATTER: body %d could not be rebuilt after painting\n", id);
    }
    return changed;
}

void MatterBody3d_SurfaceAt(const Body3d *body, Vector3d point, float *out_grip, float *out_bounce)
{
    *out_grip = 1.0f;
    *out_bounce = 1.0f;
    const MatterComponent *matter = (body && body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMatter(body->id) : NULL;
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return;
    }
    // One material (debris is nearly always): every cell is that substance, so the nearest-cell search below would only
    // find it again (MatterPalette_Substance gives entry 1 for any material then).
    if (matter->palette.count <= 1)
    {
        *out_grip = matter->palette.entries[0].grip;
        *out_bounce = matter->palette.entries[0].bounce;
        return;
    }
    // The point in the body's axes, where its cells are.
    const Vector3d local = Quaternion_RotateVectorInverse(body->orientation, VectorDiff_3d(point, body->position));
    const Substance *touched = MatterBreak_StruckSubstance(grid, &matter->palette, local);
    *out_grip = touched->grip;
    *out_bounce = touched->bounce;
}

bool MatterBody3d_BakeToPieces(EntityId id)
{
    Body3d *body = World3d_GetBody(id, NULL);
    const MatterComponent *matter = body ? EntityRegistry_GetMatter(id) : NULL;
    if (!matter)
    {
        return false;
    }
    // The substance most of its cells are made of, to carry on as the body's own SUBSTANCE once the palette is gone.
    const Substance dominant = *MatterPalette_Substance(&matter->palette, MatterGrid_DominantMaterial(MatterGrid_Get(matter->grid)));
    // A matter body's piece is only its hull: it is first given the pieces it keeps (boxes when they fit), with the
    // cells' mass. Then the matter goes; the grid had one owner, so it is freed now.
    if (!RemakeFromCells(body, true))
    {
        return false;
    }
    MatterBreak_DropMatter(id);
    EntityRegistry_AttachSubstance(id, &dominant);
    return true;
}

bool MatterBody3d_SetCellSize(EntityId id, float cell_size)
{
    Body3d *body = World3d_GetBody(id, NULL);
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
    const MatterGridId previous = MatterBreak_SwapGrid(matter, resampled);
    return MatterBreak_FinishSwap(matter, previous, resampled, MatterBody3d_Rebuild(body));
}

// ---- Destruction (the rules are world/matter_break.h's; this places the pieces as bodies and particles) ------------
// Short names for the shared helpers.
#define CellHash MatterBreak_CellHash
#define CellCentre MatterBreak_CellCentre
#define GridCentroid MatterBreak_GridCentroid
// A body-axes point as a world-local one (the body's orientation, then its position).
static Vector3d BodyToWorld(const Body3d *body, Vector3d local)
{
    return VectorSum_3d(body->position, Quaternion_RotateVector(body->orientation, local));
}
// Make one cell of the parent body (grid cell `index` at (x, y, z)) a particle of `colour`: at the cell's world position,
// moving with the body there, plus a push along `outward` and a deterministic scatter, both scaled by `kick` (no push
// for 0).
static void EmitParticle(MatterDebrisStore *matter, const Body3d *parent, const MatterGrid *grid, int x, int y, int z,
                         ColourRgba colour, Vector3d outward, float kick)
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
    particle.colour = colour;
    MatterDebris_PushParticle(matter, &particle);
}
#define AwayFrom MatterBreak_AwayFrom // Short name for the shared rule (both world-local)
// Make a new matter body of the cells of grid `grid_id` (in the parent's body axes, as MatterGrid_Extract leaves them),
// which it takes over. It copies the parent's pose, colours, flags (STATIC and PINNED cleared, so a piece cut from an
// anchored body falls), friction and the rest, the substance, `break_count`, and `look` (the parent's TexturesComponent, or NULL). It
// moves as the parent does at its own centre, plus `extra_velocity`. The collider and mass come from MatterBody3d_Rebuild.
// Returns the new id, or INVALID_ENTITY_ID (the grid still the caller's, nothing added) on failure. The world's bodies
// grow, so Body3d pointers into it are stale afterwards.
static EntityId SpawnFromCells(struct World3d *world, const Body3d *parent, const MatterPalette *palette,
                               uint32_t break_count, const TexturesComponent *look, MatterGridId grid_id,
                               Vector3d extra_velocity)
{
    const MatterGrid *grid = MatterGrid_Get(grid_id);
    if (!grid)
    {
        return INVALID_ENTITY_ID;
    }
    // A stand-in collider (a box the size of the cells' grid) and mass: the rebuild below replaces both from the cells.
    // A plain box rather than the parent's own piece, which may be a convex solid already collected when the pieces are
    // made a frame after the break (deferred fragments). The position stays the parent's, which is the frame the grid's
    // origin is measured from.
    Body3dParams params = Body3d_ParamsOf(parent);
    params.piece_count = 1;
    const float half_cell = grid->cell_size * 0.5f;
    params.pieces[0] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX,
                                     .half_extents = {half_cell * (float)grid->dim_x, half_cell * (float)grid->dim_y,
                                                      half_cell * (float)grid->dim_z},
                                     .orientation = IDENTITY_QUATERNION};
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
    const MatterComponent component = {.grid = grid_id, .palette = *palette, .break_count = break_count};
    Body3d *body = World3d_GetBody(id, NULL);
    if (!body || !EntityRegistry_AttachMatter(id, &component) || !MatterBody3d_Rebuild(body))
    {
        World3d_RemoveBody(id);
        return INVALID_ENTITY_ID;
    }
    if (look)
    {
        EntityRegistry_AttachTextures(id, look); // Its look is the parent's; a refusal leaves the body plain
    }
    return id;
}
// The break's sink for a 3D body (world/matter_break.h): what the pieces of `parent` (as it stood before the break)
// become in `world`. Debris flies away from the break's world-local `centre`, bent towards `outward`.
typedef struct BodyBreak
{
    struct World3d *world;
    const Body3d *parent;
    const MatterPalette *palette;  // The parent's materials, carried on by the new bodies (cells keep their materials)
    uint32_t break_count;          // Carried on by the new bodies
    const TexturesComponent *look; // The parent's TexturesComponent, or NULL
    Vector3d centre;
    Vector3d outward;
} BodyBreak;

// Sink: a group of cells becomes a new matter body (SpawnFromCells), moving away from the break at `kick`.
static EntityId BodyBreak_Spawn(void *context, MatterGridId cells, float kick)
{
    const BodyBreak *b = (const BodyBreak *)context;
    const MatterGrid *grid = MatterGrid_Get(cells);
    if (!grid)
    {
        return INVALID_ENTITY_ID;
    }
    const Vector3d at = BodyToWorld(b->parent, GridCentroid(grid));
    return SpawnFromCells(b->world, b->parent, b->palette, b->break_count, b->look, cells,
                          VectorScale_3d(AwayFrom(at, b->centre, b->outward), kick));
}

// Sink: one cell becomes a particle of the world's debris, flying away from the break at `kick`.
static void BodyBreak_Particle(void *context, const MatterGrid *grid, int x, int y, int z, float kick)
{
    const BodyBreak *b = (const BodyBreak *)context;
    const Vector3d at = BodyToWorld(b->parent, CellCentre(grid, x, y, z));
    // The particle is the colour of its cell's look (the parent's fill colour when the look has none).
    const MatterLook *look = MatterPalette_Look(b->palette, MatterGrid_MaterialAt(grid, x, y, z));
    const ColourRgba colour = (look->colour.a > 0) ? look->colour : b->parent->fill_colour;
    EmitParticle(b->world->matter, b->parent, grid, x, y, z, colour, AwayFrom(at, b->centre, b->outward), kick);
}

// What a deferred break keeps of its BodyBreak (whose pointers are to the break's own stack): copies of the parent as it
// stood, its materials and look, and the directions the pieces fly in. The world is the one finishing it.
typedef struct BodyBreakSaved
{
    Body3d parent;
    MatterPalette palette;
    uint32_t break_count;
    bool has_look;
    TexturesComponent look;
    Vector3d centre;
    Vector3d outward;
} BodyBreakSaved;

// Sink: keep the break's removed matter for the next frame (MatterBody3d_FinishPending) instead of cutting it up now.
static bool BodyBreak_Defer(void *context, MatterGridId taken, const MatterFragmentJob *job)
{
    const BodyBreak *b = (const BodyBreak *)context;
    static BodyBreakSaved saved; // Large: kept off the stack (the matter code runs on one thread); copied by the store
    saved = (BodyBreakSaved){.parent = *b->parent, .palette = *b->palette, .break_count = b->break_count,
                             .has_look = b->look != NULL, .centre = b->centre, .outward = b->outward};
    if (b->look)
    {
        saved.look = *b->look;
    }
    return MatterDebris_DeferFragments(b->world->matter, taken, job, &saved, sizeof saved);
}

void MatterBody3d_FinishPending(struct World3d *world)
{
    MatterDebrisStore *matter = world ? world->matter : NULL;
    MatterPendingFragments pending;
    while (matter && MatterDebris_TakeReadyFragments(matter, &pending))
    {
        // The break's sink again, from the saved copies, without deferring.
        const BodyBreakSaved *saved = (const BodyBreakSaved *)pending.context;
        const BodyBreak context = {.world = world, .parent = &saved->parent, .palette = &saved->palette,
                                   .break_count = saved->break_count, .look = saved->has_look ? &saved->look : NULL,
                                   .centre = saved->centre, .outward = saved->outward};
        const MatterBreakSink sink = {.context = (void *)&context, .spawn = BodyBreak_Spawn, .particle = BodyBreak_Particle};
        MatterDebris_FinishFragments(matter, &pending, &sink);
    }
}
// Whether the body `id` is the matter body of `world` (so a removal there is valid), with its cells and a copy of its
// palette. Fetched again each time, since adding or removing bodies moves the body array.
static bool FetchMatter(struct World3d *world, EntityId id, Body3d **out_body, MatterGrid **out_grid,
                        MatterPalette *out_palette)
{
    struct World3d *owner = NULL;
    Body3d *body = World3d_GetBody(id, &owner);
    const MatterComponent *matter = (body && owner == world) ? EntityRegistry_GetMatter(id) : NULL;
    MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    if (!grid)
    {
        return false;
    }
    *out_body = body;
    *out_grid = grid;
    *out_palette = matter->palette;
    return true;
}

// After a break that left the body `id` cells: shrink its grid to them and rebuild it from them.
static void SettleAfterBreak(EntityId id)
{
    MatterGrid *grid = MatterBreak_GridToSettle(id);
    Body3d *body = grid ? World3d_GetBody(id, NULL) : NULL;
    if (!body)
    {
        return; // Gone since (removed, or broken to nothing)
    }
    MatterGrid_Trim(grid);
    if (!MatterBody3d_Rebuild(body))
    {
        LOG_WARN("MATTER: body %d could not be rebuilt after a break\n", id);
    }
}

// MatterDebris_SettlePending's step for 3D: settle one body (the context is unused).
static void SettleBody(void *context, EntityId id)
{
    (void)context;
    SettleAfterBreak(id);
}

void MatterBody3d_RebuildPending(struct World3d *world)
{
    MatterDebrisStore *store = world ? world->matter : NULL;
    if (store)
    {
        MatterDebris_SettlePending(store, SettleBody, NULL);
    }
}

// A matter body whose cells are all gone keeps the pieces it has of its own: it becomes an ordinary body of them, weighing
// what they weighed (each the density of the palette material it named; a static body stays static). The matter component
// and its grid go. False (nothing changed) when it has no pieces of its own, or they cannot be made a body.
bool MatterBody3d_Reshape(Body3d *body, const Body3dParams *params)
{
    MatterGrid *grid = body ? Matter_GridOf(body->id) : NULL;
    Body3d made;
    if (!grid || !params || !Body3d_MakeInPlace(params, &made))
    {
        return false;
    }
    const Body3d previous = *body;
    const Vector3d previous_origin = grid->origin;
    grid->origin = VectorDiff_3d(grid->origin, Body3d_CentreShift(params, &made));
    made.id = body->id;
    *body = made;
    if (MatterBody3d_Rebuild(body))
    {
        return true;
    }
    *body = previous;
    grid->origin = previous_origin;
    return false;
}
bool MatterBody3d_KeepOwnPieces(Body3d *body)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(body->id);
    if (!matter || Body3d_PieceCountWithRole(body, PIECE_ROLE_ORDINARY) == 0)
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    Body3dMass total = {0};
    int kept = 0;
    for (int p = 0; p < body->piece_count; p++)
    {
        if (body->pieces[p].role == PIECE_ROLE_MATTER_HULL)
        {
            continue;
        }
        Body3dMass part;
        if (!Body3d_PieceMass(&body->pieces[p], MatterPalette_Substance(&matter->palette, body->pieces[p].material)->density,
                              &part))
        {
            return false;
        }
        total = Body3dMass_Add(&total, &part);
        params.pieces[kept++] = body->pieces[p];
    }
    params.piece_count = kept;
    params.has_mass_properties = false; // The pieces' own volumes give the centre and the inertia
    params.mass = (params.mass > 0.0f) ? total.mass : 0.0f;
    Body3d made;
    if (!Body3d_MakeInPlace(&params, &made))
    {
        return false;
    }
    made.id = body->id;
    MatterBreak_DropMatter(body->id); // The matter is read above; its grid has one owner
    World3d_ApplyAttachedComponents(&made);
    *body = made;
    return true;
}
int MatterBody3d_RemoveInRadius(struct World3d *world, EntityId id, Vector3d centre, float radius, Vector3d outward, float kick,
                              float severity)
{
    Body3d *body;
    MatterGrid *grid;
    MatterPalette palette;
    if (!world || !(radius > 0.0f) || !isfinite(radius) || !isfinite(centre.x) || !isfinite(centre.y) ||
        !isfinite(centre.z) || !FetchMatter(world, id, &body, &grid, &palette))
    {
        return 0;
    }
    // The parent as it is before the break (its pose is the frame of the grid, until the rebuild at the end), and the
    // break's seed: the body's break count (unless the struck substance has no variation) and its cell count, so the
    // same break of the same body lays its fragments out the same way, after an undo too.
    const Body3d parent = *body;
    const uint32_t break_count = EntityRegistry_GetMatter(id)->break_count;
    const Vector3d local_centre = Quaternion_RotateVectorInverse(parent.orientation, VectorDiff_3d(centre, parent.position));
    const Substance *struck = MatterBreak_StruckSubstance(grid, &palette, local_centre);
    const unsigned int seed = ((struck->variation > 0.0f ? break_count : 0u) * 0x9E3779B9u) ^ (unsigned int)grid->solid_count;
    TexturesComponent look_copy;
    const TexturesComponent *registered_look = EntityRegistry_GetTextures(id);
    const bool has_look = registered_look != NULL;
    if (has_look)
    {
        look_copy = *registered_look;
    }
    const TexturesComponent *look = has_look ? &look_copy : NULL;
    // The break itself (world/matter_break.h), in the body's axes; its pieces become bodies and particles here.
    const BodyBreak context = {.world = world, .parent = &parent, .palette = &palette,
                               .break_count = break_count + 1u, .look = look, .centre = centre, .outward = outward};
    // The removed matter's debris and particles are made next frame (BodyBreak_Defer, MatterBody3d_FinishPending).
    const MatterBreakSink sink = {.context = (void *)&context, .spawn = BodyBreak_Spawn, .particle = BodyBreak_Particle,
                                  .defer = BodyBreak_Defer};
    EntityId debris_ids[MATTER_MAX_DEBRIS_PER_BREAK]; // Registered with the world's ring once the parent is settled
    int debris_count = 0;
    const int removed_count = MatterBreak_Apply(grid, &palette, local_centre, radius, severity, seed, kick,
                                                MATTER_MAX_DEBRIS_PER_BREAK, &sink, debris_ids, &debris_count);
    if (removed_count == 0)
    {
        return 0;
    }
    // The parent: fetched again (the world's bodies grew), shrunk to the cells it kept and rebuilt from them, or removed
    // when nothing is left.
    if (grid->solid_count <= 0)
    {
        Body3d *left = World3d_GetBody(id, NULL);
        if (!left || !MatterBody3d_KeepOwnPieces(left))
        {
            World3d_RemoveBody(id);
        }
    }
    else
    {
        // Rebuilt now, or at the end of the matter system's hit loop when it defers rebuilds (once for all its hits).
        if (!MatterDebris_DeferRebuild(world->matter, id))
        {
            SettleAfterBreak(id);
        }
        // One more break: the next is laid out from a new seed (fetched again: attaching the debris' components may
        // have moved the component store).
        MatterComponent *matter = EntityRegistry_GetMatter(id);
        if (matter)
        {
            matter->break_count = break_count + 1u;
        }
    }
    // Last, the debris bodies are entered in the ring (its oldest bodies are removed when it is full, which may renumber).
    for (int i = 0; i < debris_count; i++)
    {
        MatterDebris_PushBody(world->matter, debris_ids[i]);
    }
    return removed_count;
}

// The materials of `world`'s volume as a matter palette: volume material m is tile m - 1 (World3d_MaterialOfTile), each
// of the default substance, in its tile's colour. The palette holds MATTER_MAX_MATERIALS; later tiles read as the first.
static MatterPalette VolumePalette(void)
{
    MatterPalette palette = MatterPalette_Single(Substance_Default());
    const int count = ClampInt(TilePalette_TypeCount(), 1, MATTER_MAX_MATERIALS);
    for (int m = 0; m < count; m++)
    {
        palette.entries[m] = Substance_Default();
        palette.looks[m] = MatterLook_Default();
        palette.looks[m].colour = TilePalette_ColourForType(World3d_TileOfMaterial(m + 1), palette.looks[m].colour);
    }
    palette.count = count;
    return palette;
}

int MatterBody3d_BreakVolume(struct World3d *world, Vector3d centre, float radius, Vector3d outward, float kick,
                             float severity)
{
    if (!world || !(radius > 0.0f) || !isfinite(radius) || !isfinite(centre.x) || !isfinite(centre.y) ||
        !isfinite(centre.z))
    {
        return 0;
    }
    World3d_SyncVolume(world); // As the grid is now
    MatterGrid *volume = World3d_Volume(world);
    if (!volume || volume->solid_count <= 0)
    {
        return 0;
    }
    // The volume breaks as a body's cells do, through the same sink, with a stand-in parent: a static body at the
    // world's origin, unturned (so its axes are the world's and the volume's cells are already in them), in the
    // world's friction and restitution. Its pieces fall as debris bodies and particles; what is left stays (an anchored sink).
    const MatterPalette palette = VolumePalette();
    Body3d parent = {0};
    parent.orientation = IDENTITY_QUATERNION;
    parent.flags = Body3d_DefaultFlags();
    parent.restitution = world->restitution;
    parent.friction = world->friction;
    parent.fill_colour = palette.looks[0].colour;
    parent.line_colour = parent.fill_colour;
    const BodyBreak context = {.world = world, .parent = &parent, .palette = &palette, .break_count = 0u, .look = NULL,
                               .centre = centre, .outward = outward};
    const MatterBreakSink sink = {.context = (void *)&context, .spawn = BodyBreak_Spawn, .particle = BodyBreak_Particle,
                                  .defer = BodyBreak_Defer, .anchored = true};
    EntityId debris_ids[MATTER_MAX_DEBRIS_PER_BREAK];
    int debris_count = 0;
    const unsigned int seed = (unsigned int)volume->solid_count * 0x9E3779B9u;
    const int removed_count = MatterBreak_Apply(volume, &palette, centre, radius, severity, seed, kick,
                                                MATTER_MAX_DEBRIS_PER_BREAK, &sink, debris_ids, &debris_count);
    if (removed_count > 0)
    {
        // Layer 0 mirrors the 2D grid's solid cells (World3d_SyncVolume): a floor-layer cell the break took is taken
        // from the grid too, so the next mirror keeps it gone. Only the columns the break could reach are looked at.
        Space2d *space = &world->base.grid_space.space;
        const int reach = (int)ceilf(radius) + 2; // One substance (reach factor 1), the loose cells' ring, and a margin
        const int col0 = (int)floorf(centre.x - volume->origin.x), row0 = (int)floorf(centre.y - volume->origin.y);
        bool changed = false;
        for (int row = ClampInt(row0 - reach, 0, volume->dim_y - 1); row <= ClampInt(row0 + reach, 0, volume->dim_y - 1); row++)
        {
            for (int col = ClampInt(col0 - reach, 0, volume->dim_x - 1); col <= ClampInt(col0 + reach, 0, volume->dim_x - 1);
                 col++)
            {
                Cell *cell = (col < space->columns && row < space->rows && space->cells.items)
                                 ? (Cell *)((char *)space->cells.items + (size_t)((row * space->columns) + col) * space->cells.elem_bytes)
                                 : NULL;
                if (cell && (cell->flags & CELL_FLAG_SOLID) && !MatterGrid_CellAt(volume, col, row, 0))
                {
                    cell->flags &= ~CELL_FLAG_SOLID;
                    changed = true;
                }
            }
        }
        if (changed)
        {
            Space_NoteCellsChanged(space);
        }
    }
    for (int i = 0; i < debris_count; i++)
    {
        MatterDebris_PushBody(world->matter, debris_ids[i]);
    }
    return removed_count;
}
