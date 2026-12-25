/**********************************************************************************************
*
MATTER DEBRIS MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_debris.h"
#include "world/world3d.h" // World3d_BodyOfId, World3d_RemoveBody
#include "world/universe.h"        // A 2D debris entity by id (World2d.matter2d's ring)
#include "system/command_system.h" // EnqueueDeleteEntity (a 2D debris entity is removed by the command queue)

// Whether debris object `id` (a 3D body, or a 2D matter entity) still exists.
static bool DebrisAlive(EntityId id)
{
    return World3d_BodyOfId(id, NULL) != NULL || Universe_GetEntityByID(&G_Universe, id, NULL) != NULL;
}

// Remove debris object `id`: a 3D body at once, a 2D entity through the command queue (its world may be updating).
static void RemoveDebris(EntityId id)
{
    if (World3d_BodyOfId(id, NULL))
    {
        World3d_RemoveBody(id);
    }
    else
    {
        EnqueueDeleteEntity(id);
    }
}
// What a particle keeps of its speed when it bounces on the floor: the vertical (reversed) and the horizontal.
#define PARTICLE_BOUNCE_VERTICAL 0.4f
#define PARTICLE_BOUNCE_HORIZONTAL 0.7f
void MatterDebris_PushParticle(MatterWorld3d *matter, const MatterParticle *particle)
{
    // Ring write: the slot after the newest; a full ring reuses the oldest slot and the ring's start moves on.
    const int slot = (matter->particle_first + matter->particle_count) % MATTER_MAX_PARTICLES;
    matter->particles[slot] = *particle;
    if (matter->particle_count == MATTER_MAX_PARTICLES)
    {
        matter->particle_first = (matter->particle_first + 1) % MATTER_MAX_PARTICLES;
    }
    else
    {
        matter->particle_count++;
    }
}
void MatterDebris_PushBody(MatterWorld3d *matter, EntityId id)
{
    // Drop ids of bodies deleted another way, keeping the order of the rest.
    int kept = 0;
    for (int i = 0; i < matter->debris_count; i++)
    {
        const EntityId existing = matter->debris_bodies[(matter->debris_first + i) % MATTER_MAX_DEBRIS_BODIES];
        if (DebrisAlive(existing))
        {
            // The write index never passes the read index, so compacting in place is safe.
            matter->debris_bodies[(matter->debris_first + kept) % MATTER_MAX_DEBRIS_BODIES] = existing;
            kept++;
        }
    }
    matter->debris_count = kept;
    // A full ring gives up its oldest body.
    if (matter->debris_count == MATTER_MAX_DEBRIS_BODIES)
    {
        RemoveDebris(matter->debris_bodies[matter->debris_first]);
        matter->debris_first = (matter->debris_first + 1) % MATTER_MAX_DEBRIS_BODIES;
        matter->debris_count--;
    }
    matter->debris_bodies[(matter->debris_first + matter->debris_count) % MATTER_MAX_DEBRIS_BODIES] = id;
    matter->debris_count++;
}

bool MatterDebris_DeferRebuild(MatterWorld3d *matter, EntityId id)
{
    if (!matter || !matter->defer_rebuilds)
    {
        return false;
    }
    // Already waiting: one rebuild covers every break of this update.
    for (int i = 0; i < matter->pending_rebuild_count; i++)
    {
        if (matter->pending_rebuilds[i] == id)
        {
            return true;
        }
    }
    if (matter->pending_rebuild_count >= MATTER_MAX_HITS)
    {
        return false;
    }
    matter->pending_rebuilds[matter->pending_rebuild_count++] = id;
    return true;
}
void MatterDebris_Step(MatterWorld3d *matter, Vector3d gravity, float dt)
{
    int kept = 0;
    for (int i = 0; i < matter->particle_count; i++)
    {
        MatterParticle p = *MatterDebris_ParticleAt(matter, i);
        // Gravity, then the move.
        p.velocity = VectorSum_3d(p.velocity, VectorScale_3d(gravity, dt));
        p.position = VectorSum_3d(p.position, VectorScale_3d(p.velocity, dt));
        // The floor (z = 0): a particle resting on it sits at its half size; a downward arrival bounces.
        if (p.position.z < p.half_size)
        {
            p.position.z = p.half_size;
            if (p.velocity.z < 0.0f)
            {
                p.velocity.z = -p.velocity.z * PARTICLE_BOUNCE_VERTICAL;
            }
            p.velocity.x *= PARTICLE_BOUNCE_HORIZONTAL;
            p.velocity.y *= PARTICLE_BOUNCE_HORIZONTAL;
        }
        p.age += dt;
        if (p.age < p.life)
        {
            // Compact the live ones towards the ring's start (the write index never passes the read index).
            matter->particles[(matter->particle_first + kept) % MATTER_MAX_PARTICLES] = p;
            kept++;
        }
    }
    matter->particle_count = kept;
}
float MatterDebris_Alpha(const MatterParticle *particle)
{
    const float fade_start = particle->life * (1.0f - MATTER_PARTICLE_FADE);
    if (particle->age <= fade_start)
    {
        return 1.0f;
    }
    const float alpha = 1.0f - (particle->age - fade_start) / (particle->life - fade_start);
    return alpha > 0.0f ? alpha : 0.0f;
}
