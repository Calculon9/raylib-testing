#include <math.h>
#include <stdlib.h>
#include "common/log.h" // A burst is logged
#include "system/entities/fluid_system.h"
#include "entities/entity_registry.h"
#include "entities/fluid_catalogue.h"
#include "physics/matter_grid.h"
#include "world/matter_break.h"  // MatterBreak_CellHash (the drops' scatter)
#include "world/matter_debris.h" // The drops are debris particles
#include "world/fluid_spill.h" // FluidSpill_Add / FluidSpill_Update (where the jets' liquid goes)
#include "system/entities/damage_system.h" // DamageRules_ApplyToHealth (hazards, jets, drowning)
#include "system/entities/matter_system.h" // MatterSystem_Blast (a container bursting)
#include "world/world3d.h"

#define FLUID_MAX_CONTAINERS 32  // Containers whose interior is kept at once (a further one does not leak)
#define FLUID_SIDES 6            // Opening groups: one per axis direction of the body
#define FLUID_JET_SEGMENTS 6     // Ray segments a jet's curve is traced with
#define FLUID_JET_SECONDS 1.2f   // The flight time the trace covers
#define FLUID_DROPS_PER_STEP 2   // Drops an opening sends out each update
#define FLUID_DROP_LIFE 1.5f     // Seconds a drop lives
#define FLUID_DROP_HALF_SIZE 0.03f
#define FLUID_JET_BACK_OFF 0.01f // Of a segment: how far before what stopped it a jet ends
#define FLUID_DROP_SCATTER 0.08f // A drop's velocity scatter, as a share of the jet's speed
#define FLUID_JET_HARM_FROM 50.0f   // kPa: a jet's dynamic pressure (rho v^2 / 2) below this does not hurt
#define FLUID_JET_HARM_PER_KPA 0.1f // Health a second per kPa of dynamic pressure above that
#define FLUID_DRAG 1.5f             // Per second, fully under: how fast liquid slows what moves in it
#define FLUID_VISCOSITY_DRAG 20.0f  // Extra drag per second per Pa s of the fluid's viscosity
#define FLUID_HEAD_SHARE 0.1f       // The top share of a body's height that is its head (it breathes there)
#define FLUID_MAX_BREATHERS 64      // Bodies whose breath is kept at once (more do not drown)
#define FLUID_MAX_REMOVALS 64       // Bodies one update may defeat (more are removed by a later one)
#define FLUID_MAX_BURSTS 8          // Containers one update may burst (more burst at a later one)
#define FLUID_BURST_REACH 0.75f     // A burst's blast radius over the cube root of the capacity (past a cube's walls)
#define FLUID_BURST_MAX_SPEED 30.0f // m/s: the fastest a burst throws its pieces (sqrt of the kPa over the outside's)
// A container that burst this update: where and how hard its blast is.
typedef struct FluidBurst
{
    Vector3d centre;
    float radius;
    float speed;
} FluidBurst;

// What is known of one container's cells: its interior (found while sealed) and its openings (since the cells' last
// change), all in the body's axes.
typedef struct FluidContainer
{
    bool used;
    EntityId id;
    MatterGridId grid;             // The grid and revision the openings were found for
    unsigned int revision;
    bool has_interior;             // Found while sealed; until then the container cannot leak
    Vector3d interior_low, interior_high;
    Vector3d axes_shift;           // The body's Body3d.axes_shift the box was last placed for
    float opening_area[FLUID_SIDES];       // m^2 of open faces per side (0: none)
    Vector3d opening_centre[FLUID_SIDES];  // Their mean face centre
} FluidContainer;

static FluidContainer s_containers[FLUID_MAX_CONTAINERS];
static unsigned int s_drop_salt; // Moves on with every drop, so drops scatter differently
// The six axis directions, in the order of the opening sides.
static const int s_sides[FLUID_SIDES][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

// A body's breath (bodies with health breathe; their head under liquid holds it, and out of breath they drown).
typedef struct FluidBreather
{
    bool used;
    EntityId id;
    float breath; // Seconds left, 0 .. FLUID_BREATH_SECONDS
} FluidBreather;

static FluidBreather s_breathers[FLUID_MAX_BREATHERS];
static EntityId s_removals[FLUID_MAX_REMOVALS]; // Bodies defeated this update, removed at its end (removal renumbers)
static int s_removal_count;

// Take `amount` from body `id`'s health (when it has health left); a defeated body is noted for removal.
static void Harm(EntityId id, float amount)
{
    if (amount <= 0.0f || !DamageRules_ApplyToHealth(id, amount))
    {
        return;
    }
    for (int i = 0; i < s_removal_count; i++)
    {
        if (s_removals[i] == id)
        {
            return;
        }
    }
    if (s_removal_count < FLUID_MAX_REMOVALS)
    {
        s_removals[s_removal_count++] = id;
    }
}

// The breath record of `id`, else (when `create` is set) a free one at full breath: unused, or its body without health.
// NULL when there is none.
static FluidBreather *Breather_For(EntityId id, bool create)
{
    FluidBreather *free_slot = NULL;
    for (int i = 0; i < FLUID_MAX_BREATHERS; i++)
    {
        FluidBreather *b = &s_breathers[i];
        if (b->used && b->id == id)
        {
            return b;
        }
        if (!free_slot && (!b->used || !EntityRegistry_GetHealth(b->id)))
        {
            free_slot = b;
        }
    }
    if (free_slot && create)
    {
        *free_slot = (FluidBreather){.used = true, .id = id, .breath = FLUID_BREATH_SECONDS};
        return free_slot;
    }
    return NULL;
}

float FluidSystem_Breath(EntityId id)
{
    const FluidBreather *b = Breather_For(id, false);
    return b ? b->breath : FLUID_BREATH_SECONDS;
}

// The world-local box round body `body` as it stands (its bounds' corners turned and moved).
static void BodyBox(const Body3d *body, Vector3d *out_low, Vector3d *out_high)
{
    Vector3d corners[8];
    Body3d_BoundsCorners(body, corners);
    *out_low = corners[0];
    *out_high = corners[0];
    for (int k = 1; k < 8; k++)
    {
        *out_low = VectorMin_3d(*out_low, corners[k]);
        *out_high = VectorMax_3d(*out_high, corners[k]);
    }
}

// Let `dt` of flow through body `index`'s pipe (its FLUID `fluid` of `type`) to the container it names, when that is a
// FLUID body of the same world. Each end is the container's bottom, its inner height the height of its bounds.
static void FlowThroughPipe(World3d *world, int index, FluidComponent *fluid, const FluidType *type, float dt)
{
    if (fluid->pipe_area <= 0.0f || fluid->valve <= 0.0f || fluid->pipe_to == INVALID_ENTITY_ID)
    {
        return;
    }
    FluidComponent *other = EntityRegistry_GetFluid(fluid->pipe_to);
    const FluidType *other_type = other ? FluidCatalogue_Get(other->fluid_type) : NULL;
    const Body3d *other_body = NULL;
    for (int i = 0; other_type && i < World3d_BodyCount(world); i++)
    {
        other_body = (World3d_Bodies(world)[i].id == fluid->pipe_to) ? &World3d_Bodies(world)[i] : other_body;
    }
    if (!other_body)
    {
        return; // No such container here (gone, or in another world): nothing flows
    }
    Vector3d low, high, other_low, other_high;
    BodyBox(&World3d_Bodies(world)[index], &low, &high);
    BodyBox(other_body, &other_low, &other_high);
    FluidPipeEnd a = {fluid, type->density, low.z, high.z - low.z};
    FluidPipeEnd b = {other, other_type->density, other_low.z, other_high.z - other_low.z};
    FluidComponent_PipeFlow(&a, &b, -World3d_Gravity(world).z, fluid->pipe_area * fluid->valve, dt);
}
// What the world's spilt liquid does to body `index` over `dt`: it floats it (rho V g up at the liquid's centre, for the
// part of its bounds under), slows it (drag by the share under and the fluid's viscosity), hurts it by the fluid's hazard
// (by that share), and, when its head is under, uses its breath, then drowns it. A sleeping body that would not float
// is left resting.
static void ImmerseBody(World3d *world, int index, float pull, float dt)
{
    Body3d *body = &World3d_Bodies(world)[index];
    HealthComponent *health = EntityRegistry_GetHealth(body->id);
    if (body->id == INVALID_ENTITY_ID || (body->inv_mass <= 0.0f && !health))
    {
        return; // Static and unhurt: nothing to do (and a large static floor would be costly to measure)
    }
    Vector3d low, high;
    BodyBox(body, &low, &high);
    const FluidSpillSubmersion under = FluidSpill_Submerged(world, low, high);
    const FluidType *type = (under.volume > 0.0f) ? FluidCatalogue_Get(under.fluid_type) : NULL;
    if (type)
    {
        const Vector3d size = VectorDiff_3d(high, low);
        const float share = fminf(under.volume / fmaxf(size.x * size.y * size.z, 1.0e-6f), 1.0f);
        const float buoyancy = type->density * under.volume; // The mass of the liquid it pushes aside
        if (body->inv_mass > 0.0f && pull > 0.0f && (!body->asleep || buoyancy * body->inv_mass > 1.0f))
        {
            Body3d_ApplyImpulse(body, under.centre, (Vector3d){0.0f, 0.0f, buoyancy * pull * dt});
            const float slow = fminf((FLUID_DRAG + FLUID_VISCOSITY_DRAG * type->viscosity) * share * dt, 1.0f);
            body->linear_velocity = VectorScale_3d(body->linear_velocity, 1.0f - slow);
            body->angular_velocity = VectorScale_3d(body->angular_velocity, 1.0f - slow);
        }
        if (health)
        {
            Harm(body->id, type->damage_per_second * share * dt);
        }
    }
    if (!health)
    {
        return;
    }
    // The head: the top share of its height, under when liquid fills most of it.
    const Vector3d head_low = {low.x, low.y, high.z - FLUID_HEAD_SHARE * (high.z - low.z)};
    const Vector3d head_size = VectorDiff_3d(high, head_low);
    const bool head_under = under.volume > 0.0f &&
                            FluidSpill_Submerged(world, head_low, high).volume >
                                0.5f * head_size.x * head_size.y * head_size.z;
    FluidBreather *b = Breather_For(body->id, head_under);
    if (!b)
    {
        return;
    }
    if (head_under)
    {
        b->breath = fmaxf(b->breath - dt, 0.0f);
        if (b->breath <= 0.0f)
        {
            Harm(body->id, FLUID_DROWN_DAMAGE * dt);
        }
    }
    else
    {
        b->breath = fminf(b->breath + FLUID_BREATH_RECOVERY * dt, FLUID_BREATH_SECONDS);
        b->used = b->breath < FLUID_BREATH_SECONDS; // Full again: the record is free
    }
}

// The container record of `id`: its own, else a free one (unused, or its body no longer holds a FLUID), cleared. NULL
// when every record is in use.
static FluidContainer *Container_For(EntityId id)
{
    FluidContainer *free_slot = NULL;
    for (int i = 0; i < FLUID_MAX_CONTAINERS; i++)
    {
        FluidContainer *c = &s_containers[i];
        if (c->used && c->id == id)
        {
            return c;
        }
        if (!free_slot && (!c->used || !EntityRegistry_GetFluid(c->id)))
        {
            free_slot = c;
        }
    }
    if (free_slot)
    {
        *free_slot = (FluidContainer){.used = true, .id = id, .revision = ~0u}; // ~0: not surveyed yet
    }
    return free_slot;
}

// The centre of cell (x, y, z) in the body's axes; any x, y, z (outside the grid too).
static Vector3d CellCentre(const MatterGrid *grid, int x, int y, int z)
{
    return VectorSum_3d(grid->origin, VectorScale_3d((Vector3d){x + 0.5f, y + 0.5f, z + 0.5f}, grid->cell_size));
}

// Whether `point` is inside the box low .. high.
static bool InBox(Vector3d point, Vector3d low, Vector3d high)
{
    return point.x >= low.x && point.x <= high.x && point.y >= low.y && point.y <= high.y && point.z >= low.z &&
           point.z <= high.z;
}

// Breadth-first flood of the empty cells reached from outside the grid: every empty cell on the grid's edge, then
// their empty neighbours. Marks reached[index]; `queue` holds a cell count of ints.
static void FloodFromOutside(const MatterGrid *grid, unsigned char *reached, int *queue)
{
    int head = 0, tail = 0;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                const bool edge = x == 0 || y == 0 || z == 0 || x == grid->dim_x - 1 || y == grid->dim_y - 1 ||
                                  z == grid->dim_z - 1;
                const int index = MatterGrid_Index(grid, x, y, z);
                if (edge && !MatterGrid_IsSolid(grid, x, y, z))
                {
                    reached[index] = 1;
                    queue[tail++] = index;
                }
            }
        }
    }
    while (head < tail)
    {
        const int index = queue[head++];
        const int x = index % grid->dim_x, y = (index / grid->dim_x) % grid->dim_y, z = index / (grid->dim_x * grid->dim_y);
        for (int s = 0; s < FLUID_SIDES; s++)
        {
            const int nx = x + s_sides[s][0], ny = y + s_sides[s][1], nz = z + s_sides[s][2];
            if (nx < 0 || ny < 0 || nz < 0 || nx >= grid->dim_x || ny >= grid->dim_y || nz >= grid->dim_z)
            {
                continue;
            }
            const int next = MatterGrid_Index(grid, nx, ny, nz);
            if (!reached[next] && !MatterGrid_IsSolid(grid, nx, ny, nz))
            {
                reached[next] = 1;
                queue[tail++] = next;
            }
        }
    }
}

// Find the container's interior (while it is sealed) or its openings, for the grid's current cells.
static void Container_Survey(FluidContainer *c, const MatterGrid *grid)
{
    const int count = MatterGrid_CellCount(grid);
    unsigned char *reached = calloc((size_t)count, 1);
    int *queue = malloc((size_t)count * sizeof(int));
    if (!reached || !queue)
    {
        free(reached);
        free(queue);
        return; // Tried again at the next change of the cells
    }
    FloodFromOutside(grid, reached, queue);
    for (int s = 0; s < FLUID_SIDES; s++)
    {
        c->opening_area[s] = 0.0f;
        c->opening_centre[s] = ZERO_VECTOR_3D;
    }
    const float face_area = grid->cell_size * grid->cell_size;
    const float half = 0.5f * grid->cell_size;
    bool found_interior = false;
    for (int z = 0; z < grid->dim_z; z++)
    {
        for (int y = 0; y < grid->dim_y; y++)
        {
            for (int x = 0; x < grid->dim_x; x++)
            {
                if (MatterGrid_IsSolid(grid, x, y, z))
                {
                    continue;
                }
                const bool outside = reached[MatterGrid_Index(grid, x, y, z)];
                const Vector3d centre = CellCentre(grid, x, y, z);
                if (!c->has_interior)
                {
                    // Sealed: the unreached empty cells are the interior; their box is kept.
                    if (!outside)
                    {
                        const Vector3d low = VectorSum_3d(centre, (Vector3d){-half, -half, -half});
                        const Vector3d high = VectorSum_3d(centre, (Vector3d){half, half, half});
                        c->interior_low = found_interior ? VectorMin_3d(c->interior_low, low) : low;
                        c->interior_high = found_interior ? VectorMax_3d(c->interior_high, high) : high;
                        found_interior = true;
                    }
                    continue;
                }
                if (!outside || !InBox(centre, c->interior_low, c->interior_high))
                {
                    continue; // Only a breached interior cell can open onto the outside
                }
                for (int s = 0; s < FLUID_SIDES; s++)
                {
                    const int nx = x + s_sides[s][0], ny = y + s_sides[s][1], nz = z + s_sides[s][2];
                    const bool beyond = nx < 0 || ny < 0 || nz < 0 || nx >= grid->dim_x || ny >= grid->dim_y ||
                                        nz >= grid->dim_z;
                    // A face is open onto the grid's edge, or onto an empty cell outside the interior's box.
                    if (beyond || (!MatterGrid_IsSolid(grid, nx, ny, nz) &&
                                   !InBox(CellCentre(grid, nx, ny, nz), c->interior_low, c->interior_high)))
                    {
                        const Vector3d face = VectorSum_3d(centre, VectorScale_3d((Vector3d){(float)s_sides[s][0],
                                                                                                (float)s_sides[s][1],
                                                                                                (float)s_sides[s][2]},
                                                                                     half));
                        c->opening_area[s] += face_area;
                        c->opening_centre[s] = VectorSum_3d(c->opening_centre[s], face);
                    }
                }
            }
        }
    }
    c->has_interior = c->has_interior || found_interior;
    for (int s = 0; s < FLUID_SIDES; s++)
    {
        if (c->opening_area[s] > 0.0f)
        {
            c->opening_centre[s] = VectorScale_3d(c->opening_centre[s], face_area / c->opening_area[s]); // The mean
        }
    }
    free(reached);
    free(queue);
}

// Trace a jet from `origin` at `velocity` along its ballistic curve under `gravity`: the first dynamic body it meets
// takes `impulse` along the jet's direction there, and `harm` from its health; the static world stops it. Writes where the jet ends (a little in front
// of what stopped it, so inside the empty cell there) and returns true, or false when it meets nothing in its flight.
static bool TraceJet(World3d *world, int container_index, Vector3d origin, Vector3d velocity, Vector3d gravity,
                     float impulse, float harm, Vector3d *out_end)
{
    const float step = FLUID_JET_SECONDS / FLUID_JET_SEGMENTS;
    Vector3d point = origin;
    for (int s = 0; s < FLUID_JET_SEGMENTS; s++)
    {
        // p + v t + g t^2 / 2 at the segment's end: the ray covers the segment for t in 0 .. 1.
        const Vector3d next = VectorSum_3d(VectorSum_3d(point, VectorScale_3d(velocity, step)),
                                           VectorScale_3d(gravity, 0.5f * step * step));
        const Ray3d ray = {point, VectorDiff_3d(next, point)};
        float static_t = 1.0f, body_t = 0.0f;
        const bool static_hit = World3d_RayCastStatic(world, ray, 1.0f, &static_t);
        const int hit = World3d_RayCastExcept(world, ray, 0, container_index, &body_t);
        if (hit >= 0 && body_t <= 1.0f && (!static_hit || body_t < static_t))
        {
            const Vector3d at = VectorSum_3d(point, VectorScale_3d(ray.direction, body_t));
            const Vector3d moving = VectorSum_3d(velocity, VectorScale_3d(gravity, step * body_t));
            Body3d_ApplyImpulse(&World3d_Bodies(world)[hit], at, VectorScale_3d(VectorNormalize_3d(moving), impulse));
            Harm(World3d_Bodies(world)[hit].id, harm);
            *out_end = VectorSum_3d(point, VectorScale_3d(ray.direction, fmaxf(body_t - FLUID_JET_BACK_OFF, 0.0f)));
            return true;
        }
        if (static_hit)
        {
            *out_end = VectorSum_3d(point, VectorScale_3d(ray.direction, fmaxf(static_t - FLUID_JET_BACK_OFF, 0.0f)));
            return true;
        }
        velocity = VectorSum_3d(velocity, VectorScale_3d(gravity, step));
        point = next;
    }
    return false;
}

// Send a few drops of `colour` out from `origin` at about `velocity` (debris particles: cosmetic, they fall and fade).
static void SendDrops(World3d *world, Vector3d origin, Vector3d velocity, ColourRgba colour)
{
    MatterDebrisStore *store = world->matter; // The world's debris store (World3d_InitEngine)
    if (!store)
    {
        return;
    }
    const float scatter = FLUID_DROP_SCATTER * VectorMagnitude_3d(velocity);
    for (int i = 0; i < FLUID_DROPS_PER_STEP; i++)
    {
        const unsigned int salt = s_drop_salt++;
        const Vector3d jitter = {(MatterBreak_CellHash(0, salt) - 0.5f) * 2.0f * scatter,
                                 (MatterBreak_CellHash(1, salt) - 0.5f) * 2.0f * scatter,
                                 (MatterBreak_CellHash(2, salt) - 0.5f) * 2.0f * scatter};
        const MatterParticle drop = {.position = origin,
                                     .velocity = VectorSum_3d(velocity, jitter),
                                     .life = FLUID_DROP_LIFE,
                                     .half_size = FLUID_DROP_HALF_SIZE,
                                     .colour = colour};
        MatterDebris_PushParticle(store, &drop);
    }
}

// Let `dt` of the contents of body `index` out through its container's openings (it must hold a FLUID and MATTER).
static void LeakContainer(World3d *world, int index, FluidComponent *fluid, const FluidType *type, MatterGridId grid_id,
                          const MatterGrid *grid, float dt)
{
    Body3d *body = &World3d_Bodies(world)[index];
    FluidContainer *c = Container_For(body->id);
    if (!c)
    {
        return;
    }
    // The interior is kept in the body's axes: when a remake moved them (Body3d.axes_shift), it follows.
    const Vector3d moved = VectorDiff_3d(body->axes_shift, c->axes_shift);
    c->interior_low = VectorDiff_3d(c->interior_low, moved);
    c->interior_high = VectorDiff_3d(c->interior_high, moved);
    c->axes_shift = body->axes_shift;
    if (c->grid != grid_id || c->revision != grid->revision)
    {
        Container_Survey(c, grid);
        c->grid = grid_id;
        c->revision = grid->revision;
    }
    if (!c->has_interior)
    {
        return;
    }
    // The level: the interior box's corners as the body stands, measured up (against the pull); the liquid fills the
    // lowest share of that height by its share of the capacity.
    const Vector3d gravity = World3d_Gravity(world);
    const float pull = VectorMagnitude_3d(gravity);
    const Vector3d up = (pull > 0.0f) ? VectorScale_3d(gravity, -1.0f / pull) : (Vector3d){0.0f, 0.0f, 1.0f};
    float low = INFINITY, high = -INFINITY;
    for (int k = 0; k < 8; k++)
    {
        const Vector3d corner = {(k & 1) ? c->interior_high.x : c->interior_low.x,
                                 (k & 2) ? c->interior_high.y : c->interior_low.y,
                                 (k & 4) ? c->interior_high.z : c->interior_low.z};
        const float height = VectorDot_3d(Quaternion_RotateVector(body->orientation, corner), up);
        low = fminf(low, height);
        high = fmaxf(high, height);
    }
    const float level = low + (high - low) * (fluid->liquid_volume / fluid->capacity);
    for (int s = 0; s < FLUID_SIDES; s++)
    {
        if (c->opening_area[s] <= 0.0f)
        {
            continue;
        }
        const Vector3d arm = Quaternion_RotateVector(body->orientation, c->opening_centre[s]);
        const Vector3d at = VectorSum_3d(body->position, arm);
        const Vector3d normal = Quaternion_RotateVector(body->orientation, (Vector3d){(float)s_sides[s][0],
                                                                                     (float)s_sides[s][1],
                                                                                     (float)s_sides[s][2]});
        const FluidOutflow out = FluidComponent_Leak(fluid, type->density, pull, c->opening_area[s],
                                                     level - VectorDot_3d(arm, up), dt);
        if (out.mass_rate <= 0.0f)
        {
            continue;
        }
        // The fluid's momentum leaving: the container is pushed back, a liquid jet pushes what it hits.
        const float impulse = out.mass_rate * out.speed * dt;
        Body3d_ApplyImpulse(body, at, VectorScale_3d(normal, -impulse));
        if (out.liquid)
        {
            const Vector3d velocity = VectorSum_3d(VectorScale_3d(normal, out.speed), Body3d_PointVelocity(body, at));
            // Where the jet ends, its liquid goes into the world's volume (a spill), so none is lost.
            Vector3d end;
            // What it hits is hurt by the fluid's hazard and by the jet's force (its dynamic pressure past a threshold).
            const float pressure = 0.5f * type->density * out.speed * out.speed;
            const float harm = (type->damage_per_second + fmaxf(pressure - FLUID_JET_HARM_FROM, 0.0f) * FLUID_JET_HARM_PER_KPA) * dt;
            if (TraceJet(world, index, at, velocity, gravity, impulse, harm, &end))
            {
                FluidSpill_Add(world, end, fluid->fluid_type, out.mass_rate * dt / type->density);
            }
            SendDrops(world, at, velocity, type->colour);
        }
    }
}

void FluidSystem_UpdateWorld3d(World3d *world, float dt)
{
    if (!world)
    {
        return;
    }
    FluidBurst bursts[FLUID_MAX_BURSTS];
    int burst_count = 0;
    for (int i = 0; i < World3d_BodyCount(world); i++)
    {
        Body3d *body = &World3d_Bodies(world)[i];
        FluidComponent *fluid = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetFluid(body->id) : NULL;
        const FluidType *type = fluid ? FluidCatalogue_Get(fluid->fluid_type) : NULL;
        const MatterComponent *matter = type ? EntityRegistry_GetMatter(body->id) : NULL;
        // A body that has pieces of its own beside its cells is not a container: its interior is found by flooding the
        // cells alone, which its pieces could close or cut.
        const MatterGrid *grid = (matter && Body3d_PieceCountWithRole(body, PIECE_ROLE_ORDINARY) == 0)
                                     ? MatterGrid_Get(matter->grid)
                                     : NULL;
        if (type && dt > 0.0f)
        {
            // Heat in and out (a reacting fluid warms it), then a matter container past its burst pressure bursts
            // (once: its burst pressure is cleared), after this loop, as a blast renumbers the bodies.
            FluidComponent_Exchange(fluid, type->density, type->specific_heat, type->heat, dt);
            if (grid && FluidComponent_PastBurst(fluid) && burst_count < FLUID_MAX_BURSTS)
            {
                const float gauge = FluidComponent_Pressure(fluid) - FLUID_ATMOSPHERE;
                bursts[burst_count++] = (FluidBurst){body->position, FLUID_BURST_REACH * cbrtf(fluid->capacity),
                                                     fminf(sqrtf(fmaxf(gauge, 0.0f)), FLUID_BURST_MAX_SPEED)};
                LOG_INFO("FLUID: container %d burst at %.0f kPa, %.0f K\n", body->id, FluidComponent_Pressure(fluid), fluid->temperature);
                fluid->burst_pressure = 0.0f;
            }
        }
        if (grid && dt > 0.0f)
        {
            LeakContainer(world, i, fluid, type, matter->grid, grid, dt);
        }
        if (type && dt > 0.0f)
        {
            FlowThroughPipe(world, i, fluid, type, dt); // To the container its pipe leads to
        }
        const float mass = type ? FluidComponent_LiquidMass(fluid, type->density) : 0.0f;
        if (body->contents_mass != mass)
        {
            Body3d_SetContentsMass(body, mass);
        }
    }
    FluidSpill_Update(world, dt); // What the jets let out falls and spreads
    // Bodies in the spilt liquid (only where there is some), then the bodies defeated this update.
    if (world->spills && dt > 0.0f)
    {
        const float pull = -World3d_Gravity(world).z; // Spills settle along -z (world/fluid_spill.h)
        for (int i = 0; i < World3d_BodyCount(world); i++)
        {
            ImmerseBody(world, i, pull, dt);
        }
    }
    for (int i = 0; i < s_removal_count; i++)
    {
        World3d_RemoveBody(s_removals[i]);
    }
    s_removal_count = 0;
    // The bursts: a blast at each container's centre breaks its walls open (and what is near), and it then leaks.
    for (int i = 0; i < burst_count; i++)
    {
        MatterSystem_Blast(&world->base, bursts[i].centre, bursts[i].radius, bursts[i].speed);
    }
}
