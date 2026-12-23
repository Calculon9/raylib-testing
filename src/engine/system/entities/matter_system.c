/**********************************************************************************************
 *
 * MATTER SYSTEM MODULE (implementation)
 *
 **********************************************************************************************/
#include "system/entities/matter_system.h"
#include <math.h>
#include "common/common.h" // PI
#include "entities/entity_registry.h"
#include "world/matter_body.h" // MatterBody_RemoveInRadius and the tuning constants
#include "world/world.h"
#include "world/world3d.h"
// Whether the body `id` is exempt from damage right now.
static bool IsExempt(const MatterWorld3d *matter, EntityId id)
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
static void AddHit(MatterWorld3d *matter, const Body3d *body, const World3dEvent *event, Vector3d normal, float inverse_mass_sum)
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
void MatterSystem_ReadHits(World2d *world)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w)
    {
        return;
    }
    w->matter.hit_count = 0;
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
            AddHit(&w->matter, body, event, event->normal, inverse_mass_sum);
            AddHit(&w->matter, other, event, VectorScale_3d(event->normal, -1.0f), inverse_mass_sum);
        }
        else
        {
            AddHit(&w->matter, body, event, event->normal, body->inv_mass);
        }
    }
}
// Apply one hit: the energy of the touch to a removal radius (see the header), then the removal.
static void ApplyHit(World2d *world, const MatterHit *hit)
{
    const MatterComponent *matter = EntityRegistry_GetMatter(hit->body);
    const MatterGrid *grid = matter ? MatterGrid_Get(matter->grid) : NULL;
    const Body3d *body = World3d_BodyOfId(hit->body, NULL); // Gone when an earlier hit removed it
    if (!grid || !body)
    {
        return;
    }
    const Substance substance = matter->substance;
    const float cell_size = grid->cell_size;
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
    // Half a cell into the body from the contact point (the normal points into it), so the surface cells are caught.
    const Vector3d centre = VectorSum_3d(hit->point, VectorScale_3d(hit->normal, cell_size * 0.5f));
    // Harder hits break finer: the severity grows with each multiple of the harmless speed the impact is over it.
    const float severity = MATTER_IMPACT_SEVERITY * fmaxf(0.0f, (hit->impact_speed / MATTER_HIT_MIN_SPEED) - 1.0f);
    MatterBody_RemoveInRadius(world, hit->body, centre, radius, hit->normal, MATTER_DEBRIS_KICK * hit->impact_speed,
                              severity);
}
void MatterSystem_UpdateWorld3d(World2d *world, float dt)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w)
    {
        return;
    }
    MatterWorld3d *matter = &w->matter;
    // Exemptions run down; the spent ones leave the list.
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
    // The hits (each fetches its body again by id: a removal renumbers the bodies). Applying one can push into the debris
    // ring, which does not touch the hit list.
    for (int i = 0; i < matter->hit_count; i++)
    {
        ApplyHit(world, &matter->hits[i]);
    }
    matter->hit_count = 0;
    // The particles fall under the world's gravity (the 3D world's pull: x, in-plane y, and height down).
    MatterDebris_Step(matter, (Vector3d){w->gravity_x, world->gravity, -world->height_gravity}, dt);
}
void MatterSystem_Blast(World2d *world, Vector3d centre, float radius, float speed)
{
    World3d *w = world ? world->world3d : NULL;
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
        const Body3d *body = World3d_BodyOfId(ids[i], NULL);
        if (body && EntityRegistry_GetMatter(ids[i]))
        {
            const Vector3d away = VectorNormalize_3d(VectorDiff_3d(body->position, centre));
            MatterBody_RemoveInRadius(world, ids[i], centre, radius, away, speed, MATTER_BLAST_SEVERITY);
        }
        // What is left of the body (gone if the blast took all of it) is thrown away from the centre, less the
        // further its centre is: full speed at the centre, none at the edge of its reach. Bodies held still (no
        // inverse mass) stay put.
        Body3d *left = World3d_BodyOfId(ids[i], NULL);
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
}
void MatterSystem_Exempt(World2d *world, EntityId id, float seconds)
{
    World3d *w = world ? world->world3d : NULL;
    if (!w || id == INVALID_ENTITY_ID || !(seconds > 0.0f))
    {
        return;
    }
    MatterWorld3d *matter = &w->matter;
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