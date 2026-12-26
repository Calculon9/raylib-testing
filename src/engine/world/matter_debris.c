/**********************************************************************************************
*
MATTER DEBRIS MODULE (implementation)
*
**********************************************************************************************/
#include "world/matter_debris.h"
#include "world/world3d.h" // World3d_GetBody, World3d_RemoveBody
#include "world/universe.h"        // A 2D debris entity by id (World2d.matter2d's ring)
#include "system/command_system.h" // EnqueueDeleteEntity (a 2D debris entity is removed by the command queue)
#include "system/systems.h"        // frame_counter (the frame a deferred break was made in)
#include "memory/cmemory.h"        // TryAllocateBytes / Deallocate / MemoryCopy / MemoryMove (deferred breaks)

// Whether debris object `id` (a 3D body, or a 2D matter entity) still exists.
static bool DebrisAlive(EntityId id)
{
    return World3d_GetBody(id, NULL) != NULL || Universe_GetEntityByID(&G_Universe, id, NULL) != NULL;
}

// Remove debris object `id`: a 3D body at once, a 2D entity through the command queue (its world may be updating).
static void RemoveDebris(EntityId id)
{
    if (World3d_GetBody(id, NULL))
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
void MatterDebris_PushParticle(MatterDebrisStore *matter, const MatterParticle *particle)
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
void MatterDebris_PushBody(MatterDebrisStore *matter, EntityId id)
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

bool MatterDebris_DeferRebuild(MatterDebrisStore *matter, EntityId id)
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
// Settle every object noted by MatterDebris_DeferRebuild, then clear the list. The list is read afresh each pass, as
// `settle` may rebuild objects that note more.
void MatterDebris_SettlePending(MatterDebrisStore *matter, void (*settle)(void *context, EntityId id), void *context)
{
    for (int i = 0; i < matter->pending_rebuild_count; i++)
    {
        settle(context, matter->pending_rebuilds[i]);
    }
    matter->pending_rebuild_count = 0;
}
bool MatterDebris_DeferFragments(MatterDebrisStore *matter, MatterGridId taken, const MatterFragmentJob *job,
                                 const void *context, size_t context_bytes)
{
    if (!matter || !job || matter->pending_count >= MATTER_MAX_PENDING_FRAGMENTS || context_bytes == 0)
    {
        return false;
    }
    void *copy = TryAllocateBytes(context_bytes);
    if (!copy)
    {
        return false;
    }
    MemoryCopy(copy, context, context_bytes);
    matter->pending[matter->pending_count++] = (MatterPendingFragments){
        .taken = taken, .job = *job, .context = copy, .context_bytes = context_bytes, .frame = frame_counter.total_frames};
    return true;
}
bool MatterDebris_TakeReadyFragments(MatterDebrisStore *matter, MatterPendingFragments *out)
{
    // Oldest first, so the list is in deferring order and only its front can be ready.
    if (!matter || matter->pending_count == 0 || matter->pending[0].frame == frame_counter.total_frames)
    {
        return false; // None, or the oldest was deferred this frame (and so is every later one)
    }
    *out = matter->pending[0];
    matter->pending_count--;
    MemoryMove(&matter->pending[0], &matter->pending[1], (size_t)matter->pending_count * sizeof(MatterPendingFragments));
    return true;
}
void MatterDebris_FreePending(MatterPendingFragments *pending)
{
    if (pending->context)
    {
        Deallocate(&pending->context, pending->context_bytes);
    }
    MatterGrid_Release(pending->taken);
    pending->taken = MATTER_NO_GRID;
}
void MatterDebris_FinishFragments(MatterDebrisStore *matter, MatterPendingFragments *pending, const MatterBreakSink *sink)
{
    EntityId debris_ids[MATTER_MAX_DEBRIS_PER_BREAK];
    int debris_count = 0;
    MatterBreak_Fragment(pending->taken, &pending->job, sink, debris_ids, &debris_count);
    pending->taken = MATTER_NO_GRID; // Released by the fragmenting
    MatterDebris_FreePending(pending);
    // Entered in the ring last (its oldest bodies are removed when it is full, which may renumber).
    for (int i = 0; i < debris_count; i++)
    {
        MatterDebris_PushBody(matter, debris_ids[i]);
    }
}
void MatterDebris_ClearPending(MatterDebrisStore *matter)
{
    for (int i = 0; matter && i < matter->pending_count; i++)
    {
        MatterDebris_FreePending(&matter->pending[i]);
    }
    if (matter)
    {
        matter->pending_count = 0;
    }
}
void MatterDebris_MarkPending(const MatterDebrisStore *matter)
{
    for (int i = 0; matter && i < matter->pending_count; i++)
    {
        MatterGrid_Mark(matter->pending[i].taken);
    }
}
void MatterDebris_Step(MatterDebrisStore *matter, Vector3d gravity, float dt)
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
