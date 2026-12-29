/**********************************************************************************************
 *
 * MATTER SYSTEM MODULE (implementation)
 *
 **********************************************************************************************/
#include "system/entities/matter_system.h"
#include <math.h>
#include "common/common.h" // PI
#include "entities/entity_registry.h"
#include "world/matter_body3d.h" // MatterBody3d_RemoveInRadius and the tuning constants
#include "world/matter_break.h" // MatterBreak_StruckSubstance (a hit's substance)
#include "world/world.h"
#include "world/world3d.h"
#include "world/matter_body2d.h"  // 2D matter entities: their breaks and their world's debris store
#include "world/contact_cache.h"  // A 2D world's contacts (their closing speeds are the hits)
#include "world/universe.h"       // A 2D body by id
#include "physics/body2d.h"    // Body2d_Wake (a blasted 2D body)
#include "raylib.h"               // GetTime (the hits' time budget)
static void AgeExemptions(MatterDebrisStore *matter, float dt); // Defined with the 2D step below
// Whether the body `id` is exempt from damage right now.
static bool IsExempt(const MatterDebrisStore *matter, EntityId id)
{
    for (int i = 0; i < matter->exempt_count; i++)
    {
        if (matter->exempt[i].body == id)
        {
            return true;
        }
    }
    return false;
}
// Record a hit on `body` (when it is a matter body that is not exempt). `normal` points from the other side into `body`.
// `inverse_mass_sum` is the touch's total inverse mass (the body's plus the other's, 0 for the static world), whose
// reciprocal is the effective mass: the body's own against the static world, m_a m_b / (m_a + m_b) for two bodies, and
// the other's mass for a static body.
static void AddHit(MatterDebrisStore *matter, const Body3d *body, const World3dEvent *event, Vector3d normal, float inverse_mass_sum)
{
    if (body->id == INVALID_ENTITY_ID || !EntityRegistry_GetMatter(body->id) || IsExempt(matter, body->id) ||
        matter->hit_count >= MATTER_MAX_HITS || !(inverse_mass_sum > 0.0f))
    {
        return;
    }
    matter->hits[matter->hit_count++] = (MatterHit){.body = body->id,
                                                     .point = event->point,
                                                     .normal = normal,
                                                     .impact_speed = event->impact_speed,
                                                     .effective_mass = 1.0f / inverse_mass_sum};
}
void MatterSystem_ReadHits(World3d *world)
{
    World3d *w = world;
    if (!w)
    {
        return;
    }
    // New hits go after any carried over from the last update (MatterSystem_UpdateWorld3d's budget).
    int event_count = 0;
    const World3dEvent *events = World3d_Events(w, &event_count);
    for (int i = 0; i < event_count; i++)
    {
        const World3dEvent *event = &events[i];
        if (!event->begin || event->sensor || event->impact_speed < MATTER_HIT_MIN_SPEED)
        {
            continue;
        }
        const Body3d *body = &World3d_Bodies(w)[event->body];
        if (event->kind == WORLD3D_TOUCH_BODY)
        {
            // Both bodies take their own damage (the normal points into `body` and out of `other`).
            const Body3d *other = &World3d_Bodies(w)[event->other];
            const float inverse_mass_sum = body->inv_mass + other->inv_mass;
            AddHit(w->matter, body, event, event->normal, inverse_mass_sum);
            AddHit(w->matter, other, event, VectorScale_3d(event->normal, -1.0f), inverse_mass_sum);
        }
        else
        {
            AddHit(w->matter, body, event, event->normal, body->inv_mass);
        }
    }
}
// Apply one hit: the energy of the touch to a removal radius (see the header), then the removal.
static void ApplyHit(World *world_base, const MatterHit *hit)
{
    World3d *world = World_As3d(world_base);
    if (!world)
    {
        return;
    }
    const MatterComponent *matter = EntityRegistry_GetMatter(hit->body);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    const Body3d *body = World3d_GetBody(hit->body, NULL); // Gone when an earlier hit removed it
    if (!grid || !body)
    {
        return;
    }
    const float cell_size = grid->cell_size;
    // Half a cell into the body from the contact point (the normal points into it), so the surface cells are caught.
    const Vector3d centre = VectorSum_3d(hit->point, VectorScale_3d(hit->normal, cell_size * 0.5f));
    // The substance struck: that of the cell nearest the hit, in the body's axes.
    const Vector3d local = Quaternion_RotateVectorInverse(body->orientation, VectorDiff_3d(centre, body->position));
    const Substance substance = *MatterBreak_StruckSubstance(grid, &matter->palette, local);
    // Energy of the touch, in cells' worth of matter (a cell takes hardness * its volume to remove).
    const float energy = 0.5f * hit->effective_mass * hit->impact_speed * hit->impact_speed;
    const float cells_worth = energy / (substance.hardness * cell_size * cell_size * cell_size);
    if (cells_worth < 1.0f)
    {
        return;
    }
    // The radius of the sphere of that many cells, widened by brittleness (shatter), within the limit.
    float radius = cell_size * cbrtf((3.0f * cells_worth) / (4.0f * PI)) * (1.0f + (MATTER_SHATTER_GAIN * substance.brittleness));
    radius = fminf(radius, (float)MATTER_MAX_RADIUS_CELLS * cell_size);
    // Harder hits break finer: the severity grows with each multiple of the harmless speed the impact is over it.
    const float severity = MATTER_IMPACT_SEVERITY * fmaxf(0.0f, (hit->impact_speed / MATTER_HIT_MIN_SPEED) - 1.0f);
    MatterBody3d_RemoveInRadius(world, hit->body, centre, radius, hit->normal, MATTER_DEBRIS_KICK * hit->impact_speed,
                              severity);
}
// Apply the store's hits in order with `apply` until MATTER_HIT_BUDGET_SECONDS of this update have been spent (at least
// one, so the hits always move on). Returns how many were applied. A hit applied an update late lands where the contact
// was then, which a frame or two of motion does not show.
static int ApplyHitsWithinBudget(World *world, MatterDebrisStore *store, void (*apply)(World *, const MatterHit *))
{
    const double start = GetTime();
    int applied = 0;
    while (applied < store->hit_count && (applied == 0 || GetTime() - start < MATTER_HIT_BUDGET_SECONDS))
    {
        apply(world, &store->hits[applied]);
        applied++;
    }
    return applied;
}

// Drop the first `applied` hits of the store, keeping the rest (in order) for the next update.
static void CarryHits(MatterDebrisStore *store, int applied)
{
    const int left = store->hit_count - applied;
    for (int i = 0; i < left; i++)
    {
        store->hits[i] = store->hits[applied + i];
    }
    store->hit_count = (left > 0) ? left : 0;
}

void MatterSystem_FinishBreaks(World *world)
{
    if (!world)
    {
        return;
    }
    if (world->kind == WORLD_KIND_3D)
    {
        MatterBody3d_FinishPending((World3d *)world);
    }
    else
    {
        MatterBody2d_FinishPending((World2d *)world);
    }
}

void MatterSystem_UpdateWorld3d(World3d *world, float dt)
{
    World3d *w = world;
    if (!w)
    {
        return;
    }
    MatterDebrisStore *matter = w->matter;
    AgeExemptions(matter, dt); // Exemptions run down; the spent ones leave the list
    // The hits (each fetches its body again by id: a removal renumbers the bodies), within the frame's budget, each
    // broken body rebuilt once at the end. Applying one can push into the debris ring, which does not touch the hit list.
    matter->defer_rebuilds = true;
    const int applied = ApplyHitsWithinBudget(&world->base, matter, ApplyHit);
    matter->defer_rebuilds = false;
    MatterBody3d_RebuildPending(world);
    CarryHits(matter, applied);
    // The particles fall under the world's gravity (the 3D world's pull: x, in-plane y, and height down).
    MatterDebris_Step(matter, World3d_Gravity(w), dt);
}
// ---- 2D matter entities (world/matter_body2d.h) --------------------------------------------------------------------

// Record a hit on the 2D body `id` (when it is matter and not exempt) in `store`: at `point` with `normal` into it.
static void AddHit2d(MatterDebrisStore *store, EntityId id, Vector2d point, Vector2d normal, float closing_speed,
                     float inverse_mass_sum)
{
    if (id == INVALID_ENTITY_ID || !EntityRegistry_GetMatter(id) || IsExempt(store, id) ||
        store->hit_count >= MATTER_MAX_HITS || !(inverse_mass_sum > 0.0f))
    {
        return;
    }
    store->hits[store->hit_count++] = (MatterHit){.body = id,
                                                  .point = {point.x, point.y, 0.0f},
                                                  .normal = {normal.x, normal.y, 0.0f},
                                                  .impact_speed = closing_speed,
                                                  .effective_mass = 1.0f / inverse_mass_sum};
}

void MatterSystem_ReadHits2d(World2d *world)
{
    if (!world)
    {
        return;
    }
    // New hits go after any carried over from the last update (MatterSystem_UpdateWorld2d's budget).
    MatterDebrisStore *store = MatterDebris_ForWorld(&world->base, false);
    const ContactCache *cache = &world->contact_cache;
    for (int i = 0; i < cache->count; i++)
    {
        const SolverContact *contact = &cache->contacts[i];
        const ContactMeta *meta = &cache->meta[i];
        const bool a_matter = EntityRegistry_GetMatter(meta->id_a) != NULL;
        const bool b_matter = meta->id_b != INVALID_ENTITY_ID && EntityRegistry_GetMatter(meta->id_b) != NULL;
        if (!a_matter && !b_matter)
        {
            continue;
        }
        // The closing speed along the normal (A to B) of the two sides' velocities at the contact point, before the
        // solve (each body's own plus its spin's, w x r; the static slot does not move).
        const SolverBody *a = &cache->bodies[contact->body_a];
        const SolverBody *b = &cache->bodies[contact->body_b];
        const float ax = a->vx - (a->w * contact->ray), ay = a->vy + (a->w * contact->rax);
        const float bx = (contact->body_b == CONTACT_BODY_STATIC) ? 0.0f : b->vx - (b->w * contact->rby);
        const float by = (contact->body_b == CONTACT_BODY_STATIC) ? 0.0f : b->vy + (b->w * contact->rbx);
        const float closing = ((ax - bx) * contact->nx) + ((ay - by) * contact->ny);
        const float inverse_mass_sum = a->inv_mass + ((contact->body_b == CONTACT_BODY_STATIC) ? 0.0f : b->inv_mass);
        if (closing < MATTER_HIT_MIN_SPEED || !(inverse_mass_sum > 0.0f))
        {
            continue;
        }
        store = store ? store : MatterDebris_ForWorld(&world->base, true);
        if (!store)
        {
            return;
        }
        const Vector2d point = {meta->px, meta->py};
        const Vector2d normal = {contact->nx, contact->ny}; // From A to B: into B, so its reverse is into A
        if (a_matter)
        {
            AddHit2d(store, meta->id_a, point, VectorScale_2d(normal, -1.0f), closing, inverse_mass_sum);
        }
        if (b_matter)
        {
            AddHit2d(store, meta->id_b, point, normal, closing, inverse_mass_sum);
        }
    }
}

// Apply one hit on a 2D matter entity: the energy of the touch to a removal radius (a disc of that many cells), then the
// removal (MatterBody2d_RemoveInRadius).
static void ApplyHit2d(World *world_base, const MatterHit *hit)
{
    World2d *world = World_As2d(world_base);
    if (!world)
    {
        return;
    }
    const MatterComponent *matter = EntityRegistry_GetMatter(hit->body);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    const Body2d *entity = grid ? MatterBody2d_Get(hit->body, NULL) : NULL;
    if (!entity) // Gone when an earlier hit removed it
    {
        return;
    }
    const float cell_size = grid->cell_size;
    // The substance struck: that of the cell nearest the contact, in the entity's frame at the cells' height.
    const Vector2d offset = VectorDiff_2d((Vector2d){hit->point.x, hit->point.y}, entity->anchor_position);
    const Vector3d local = {VectorDot_2d(offset, entity->local_axis_x), VectorDot_2d(offset, entity->local_axis_y),
                            grid->origin.z + (cell_size * 0.5f)};
    const Substance substance = *MatterBreak_StruckSubstance(grid, &matter->palette, local);
    const float energy = 0.5f * hit->effective_mass * hit->impact_speed * hit->impact_speed;
    const float cells_worth = energy / (substance.hardness * cell_size * cell_size * cell_size);
    if (cells_worth < 1.0f)
    {
        return;
    }
    // The radius of the disc of that many cells, widened by brittleness (shatter), within the limit.
    float radius = cell_size * sqrtf(cells_worth / PI) * (1.0f + (MATTER_SHATTER_GAIN * substance.brittleness));
    radius = fminf(radius, (float)MATTER_MAX_RADIUS_CELLS * cell_size);
    const Vector2d normal = {hit->normal.x, hit->normal.y};
    const Vector2d centre = VectorSum_2d((Vector2d){hit->point.x, hit->point.y}, VectorScale_2d(normal, cell_size * 0.5f));
    const float severity = MATTER_IMPACT_SEVERITY * fmaxf(0.0f, (hit->impact_speed / MATTER_HIT_MIN_SPEED) - 1.0f);
    MatterBody2d_RemoveInRadius(world, hit->body, centre, radius, normal, MATTER_DEBRIS_KICK * hit->impact_speed, severity);
}

// Run the exemptions of `matter` down by `dt`, dropping the spent ones.
static void AgeExemptions(MatterDebrisStore *matter, float dt)
{
    int kept = 0;
    for (int i = 0; i < matter->exempt_count; i++)
    {
        MatterExempt exempt = matter->exempt[i];
        exempt.remaining -= dt;
        if (exempt.remaining > 0.0f)
        {
            matter->exempt[kept++] = exempt;
        }
    }
    matter->exempt_count = kept;
}

void MatterSystem_UpdateWorld2d(World2d *world, float dt)
{
    MatterDebrisStore *store = world ? MatterDebris_ForWorld(&world->base, false) : NULL;
    if (!store)
    {
        return;
    }
    AgeExemptions(store, dt);
    // The hits (each fetches its entity again by id: a break adds entities and may delete one), within the frame's
    // budget, each broken entity rebuilt once at the end.
    store->defer_rebuilds = true;
    const int applied = ApplyHitsWithinBudget(&world->base, store, ApplyHit2d);
    store->defer_rebuilds = false;
    MatterBody2d_RebuildPending(world);
    CarryHits(store, applied);
    // The particles: across the plane under its gravity (a side view's), and down to the ground under its height's.
    MatterDebris_Step(store, (Vector3d){0.0f, world->base.gravity, -world->base.height_gravity}, dt);
}

// The Blast tool in a 2D world (MatterSystem_Blast): its matter entities in reach lose the cells in the disc, and every
// entity in reach is thrown away from the centre across the plane.
static void Blast2d(World2d *world, Vector2d centre, float radius, float speed)
{
    // The entities in reach, by id: breaking matter adds entities (moving the array), so each is fetched again.
    EntityId ids[MATTER_BLAST_MAX_BODIES];
    int count = 0;
    Body2d *entity;
    LArray_ForEach(&world->bodies, Body2d *, entity)
    {
        const float reach = radius + entity->radius;
        if (count < MATTER_BLAST_MAX_BODIES && entity->id != INVALID_ENTITY_ID &&
            !(entity->roles & ENTITY_ROLE_EFFECT) &&
            VectorMagnitude_2d(VectorDiff_2d(entity->anchor_position, centre)) <= reach)
        {
            ids[count++] = entity->id;
        }
    }
    for (int i = 0; i < count; i++)
    {
        const Body2d *found = Universe_GetBody2d(&G_Universe, ids[i], NULL);
        if (found && EntityRegistry_GetMatter(ids[i]))
        {
            const Vector2d away = VectorNormalize_2d(VectorDiff_2d(found->anchor_position, centre));
            MatterBody2d_RemoveInRadius(world, ids[i], centre, radius, away, speed, MATTER_BLAST_SEVERITY);
        }
        // What is left is thrown away from the centre, less the further it is (as a body: full speed at the centre).
        Body2d *left = Universe_GetBody2d(&G_Universe, ids[i], NULL);
        if (!left || left->inverse_mass <= 0.0f)
        {
            continue;
        }
        const Vector2d offset = VectorDiff_2d(left->anchor_position, centre);
        const float distance = VectorMagnitude_2d(offset);
        const float falloff = fmaxf(0.0f, 1.0f - (distance / (radius + left->radius)));
        const Vector2d away = (distance > 1e-4f) ? VectorScale_2d(offset, 1.0f / distance) : (Vector2d){0.0f, -1.0f};
        Body2d_Wake(left);
        left->velocity = VectorSum_2d(left->velocity, VectorScale_2d(away, speed * falloff));
    }
}

void MatterSystem_Blast(World *world_base, Vector3d centre, float radius, float speed)
{
    World2d *world_2d = World_As2d(world_base);
    if (world_2d && radius > 0.0f && speed >= 0.0f)
    {
        Blast2d(world_2d, (Vector2d){centre.x, centre.y}, radius, speed);
        return;
    }
    World3d *world = World_As3d(world_base);
    World3d *w = world;
    if (!w || !(radius > 0.0f) || !(speed >= 0.0f))
    {
        return;
    }
    // The bodies in reach, by id: breaking matter adds and removes bodies (renumbering them), so the list is taken
    // first and each body is fetched again by id afterwards.
    EntityId ids[MATTER_BLAST_MAX_BODIES];
    int count = 0;
    for (int i = 0; i < World3d_BodyCount(w) && count < MATTER_BLAST_MAX_BODIES; i++)
    {
        const Body3d *body = &World3d_Bodies(w)[i];
        const float reach = radius + Body3d_BoundingRadius(body);
        if (body->id != INVALID_ENTITY_ID && VectorMagnitude_3d(VectorDiff_3d(body->position, centre)) <= reach)
        {
            ids[count++] = body->id;
        }
    }
    for (int i = 0; i < count; i++)
    {
        // Matter in the sphere is blown off, pulverised (a blast is far more severe than an impact: mostly single cells
        // with the odd chip), each piece flying away from the centre.
        const Body3d *body = World3d_GetBody(ids[i], NULL);
        if (body && EntityRegistry_GetMatter(ids[i]))
        {
            const Vector3d away = VectorNormalize_3d(VectorDiff_3d(body->position, centre));
            MatterBody3d_RemoveInRadius(world, ids[i], centre, radius, away, speed, MATTER_BLAST_SEVERITY);
        }
        // What is left of the body (gone if the blast took all of it) is thrown away from the centre, less the
        // further its centre is: full speed at the centre, none at the edge of its reach. Bodies held still (no
        // inverse mass) stay put.
        Body3d *left = World3d_GetBody(ids[i], NULL);
        if (!left || left->inv_mass <= 0.0f)
        {
            continue;
        }
        const Vector3d offset = VectorDiff_3d(left->position, centre);
        const float distance = VectorMagnitude_3d(offset);
        const float reach = radius + Body3d_BoundingRadius(left);
        const float falloff = fmaxf(0.0f, 1.0f - (distance / reach));
        // Straight at the centre there is no direction away from it: push it upwards.
        const Vector3d away = (distance > 1e-4f) ? VectorScale_3d(offset, 1.0f / distance) : (Vector3d){0.0f, 0.0f, 1.0f};
        Body3d_Wake(left);
        left->linear_velocity = VectorSum_3d(left->linear_velocity, VectorScale_3d(away, speed * falloff));
    }
    // The world's own cells in the sphere break too (their pieces fly out with the break's own push, upwards).
    MatterBody3d_BreakVolume(world, centre, radius, (Vector3d){0.0f, 0.0f, 1.0f}, speed, MATTER_BLAST_SEVERITY);
}
void MatterSystem_Exempt(World *world, EntityId id, float seconds)
{
    // A 3D world's store, or a 2D world's (made for the first matter entity nudged).
    MatterDebrisStore *matter = world ? MatterDebris_ForWorld(world, true) : NULL;
    if (!matter || id == INVALID_ENTITY_ID || !(seconds > 0.0f))
    {
        return;
    }
    // An existing entry restarts; otherwise a free slot, otherwise the entry nearest to ending.
    int slot = -1;
    for (int i = 0; i < matter->exempt_count; i++)
    {
        if (matter->exempt[i].body == id)
        {
            slot = i;
            break;
        }
    }
    if (slot < 0 && matter->exempt_count < MATTER_MAX_EXEMPT)
    {
        slot = matter->exempt_count++;
    }
    if (slot < 0)
    {
        slot = 0;
        for (int i = 1; i < matter->exempt_count; i++)
        {
            if (matter->exempt[i].remaining < matter->exempt[slot].remaining)
            {
                slot = i;
            }
        }
    }
    matter->exempt[slot] = (MatterExempt){.body = id, .remaining = seconds};
}