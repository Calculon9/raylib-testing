/**********************************************************************************************
*
MATTER DEBRIS MODULE
*
What a 3D world keeps of matter that has been knocked off a MATTER body (world/matter_body3d.h): small DEBRIS PARTICLES (a
few cells, drawn as little cubes, no collision beyond the floor), the ids of the larger pieces that became DEBRIS BODIES
(ordinary matter bodies), and the bookkeeping of the destruction step (the hits read from the last update, and the
bodies that cannot be damaged for a while). All of it is a fixed-size struct embedded in World3d (a 2D world's is
allocated, World2d.matter2d). Both rings are bounded: a full particle ring overwrites the oldest particle, and a full
debris ring removes the oldest debris body. Neither ring is saved (debris bodies are ordinary bodies after a load,
particles are gone).
*
DEFERRED FRAGMENTS. A break's removed matter only becomes looks (debris bodies and particles; the parent is already
right), so it is cut up on the next matter update rather than in the frame of the break, which has the break's other
work to do. The store keeps each such break's removed grid, how to cut it (MatterFragmentJob) and a copy of what its
object kind needs to make the pieces (an allocated `context`). Only these hold memory: MatterDebris_ClearPending frees
them (a world being destroyed), and MatterDebris_MarkPending keeps their grids through the grid store's collection.
*
**********************************************************************************************/
#ifndef MATTER_DEBRIS_H
#define MATTER_DEBRIS_H
#include <stdbool.h>
#include <stddef.h> // size_t
#include <stdint.h> // uint64_t
#include "common/common.h" // ColourRgba
#include "entities/entity_id.h"
#include "math/cvectors3d.h" // Vector3d
#include "world/matter_break.h" // MatterFragmentJob, MatterGridId (deferred fragments)
#define MATTER_MAX_PARTICLES 256     // Particles alive at once per world
#define MATTER_MAX_PENDING_FRAGMENTS 16 // Breaks whose debris waits for the next update (more are cut up at once)
#define MATTER_MAX_DEBRIS_BODIES 32  // Debris bodies a world keeps before the oldest is removed
#define MATTER_MAX_DEBRIS_PER_BREAK 12 // Debris bodies one break may make (the rest of its fragments go as particles)
#define MATTER_MAX_HITS 64           // Impacts read from one update (more are dropped)
#define MATTER_MAX_EXEMPT 8          // Bodies that can be exempt from damage at once
#define MATTER_PARTICLE_LIFE 2.5f    // Seconds a particle lives
#define MATTER_PARTICLE_FADE 0.3f    // The last fraction of its life over which it fades out
// A removed matter cell in flight: a small cube.
typedef struct MatterParticle
{
    Vector3d position;  // World-local
    Vector3d velocity;
    float age;          // Seconds since it came off
    float life;         // Seconds it lives (MATTER_PARTICLE_LIFE)
    float half_size;    // Half the cell's edge
    ColourRgba colour;  // The body's fill colour
} MatterParticle;
// One impact on a matter body, read from a begin touch event (events are indexed, and the indices go stale when a body is
// removed, so it holds ids). The damage is worked out and applied later in the frame (MatterSystem_UpdateWorld3d).
typedef struct MatterHit
{
    EntityId body;         // The body to damage
    Vector3d point;        // World-local contact point
    Vector3d normal;       // Unit; from the other side toward `body` (so into it, and the way its debris flies off)
    float impact_speed;    // Closing speed at the touch
    float effective_mass;  // Reduced mass of the touch (the body's own against the static world)
} MatterHit;
// A body that cannot be damaged for `remaining` more seconds (a nudged one).
typedef struct MatterExempt
{
    EntityId body;
    float remaining;
} MatterExempt;
// One break's removed matter waiting to be cut up (see DEFERRED FRAGMENTS): its grid, how to cut it, a copy of what the
// breaking object's kind needs to make the pieces (`context_bytes` allocated bytes, the kind's own struct) and the frame
// it was deferred in (frame_counter.total_frames).
typedef struct MatterPendingFragments
{
    MatterGridId taken;
    MatterFragmentJob job;
    void *context;
    size_t context_bytes;
    uint64_t frame;
} MatterPendingFragments;
typedef struct MatterDebrisStore
{
    MatterParticle particles[MATTER_MAX_PARTICLES]; // A ring: `particle_count` from `particle_first`, oldest first
    int particle_first;
    int particle_count;
    EntityId debris_bodies[MATTER_MAX_DEBRIS_BODIES]; // A ring of ids, oldest first
    int debris_first;
    int debris_count;
    MatterHit hits[MATTER_MAX_HITS]; // Impacts still to apply: this update's, after any carried over (MatterSystem_*)
    int hit_count;
    // While set (the matter system's hit loop), a broken object's rebuild waits in `pending_rebuilds` for the end of the
    // loop, so an object hit several times in one update is rebuilt once (MatterBody3d_RebuildPending and
    // MatterBody2d_RebuildPending).
    bool defer_rebuilds;
    EntityId pending_rebuilds[MATTER_MAX_HITS];
    int pending_rebuild_count;
    MatterExempt exempt[MATTER_MAX_EXEMPT];
    int exempt_count;
    // Breaks whose removed matter is cut into debris and particles in a later frame than the break's
    // (MatterDebris_DeferFragments), oldest first.
    MatterPendingFragments pending[MATTER_MAX_PENDING_FRAGMENTS];
    int pending_count;
} MatterDebrisStore;
// The particle at position `i` (0 = oldest) of the ring. `i` must be below particle_count.
static inline const MatterParticle *MatterDebris_ParticleAt(const MatterDebrisStore *matter, int i)
{
    return &matter->particles[(matter->particle_first + i) % MATTER_MAX_PARTICLES];
}
// Add a particle (a copy of `particle`); a full ring overwrites the oldest.
void MatterDebris_PushParticle(MatterDebrisStore *matter, const MatterParticle *particle);
// Record `id` as a debris body. Ids of bodies deleted another way are dropped first; when the ring is still full the
// oldest debris body is removed from its world (World3d_RemoveBody), which renumbers that world's bodies: a caller holding
// a Body3d pointer must fetch it again by id.
void MatterDebris_PushBody(MatterDebrisStore *matter, EntityId id);
// While `defer_rebuilds` is set, note that object `id` waits for its rebuild (once, however often it is noted). True when
// it is noted (the caller then leaves the rebuild for later); false when rebuilds are not deferred or the list is full
// (the caller rebuilds it now).
bool MatterDebris_DeferRebuild(MatterDebrisStore *matter, EntityId id);
// The deferred rebuilds' turn: calls `settle(context, id)` for each noted object in the order noted, then clears the list
// (MatterBody2d_RebuildPending and MatterBody3d_RebuildPending each pass their own settle step).
void MatterDebris_SettlePending(MatterDebrisStore *matter, void (*settle)(void *context, EntityId id), void *context);
// Move the particles on by `dt` seconds under `gravity` (world-local units per second squared): they fall, bounce on the
// floor (z = half their size) keeping 0.4 of their vertical and 0.7 of their horizontal speed, age, and are dropped at the
// end of their life. They collide with nothing else, by design.
void MatterDebris_Step(MatterDebrisStore *matter, Vector3d gravity, float dt);
// A particle's opacity (1 until the last MATTER_PARTICLE_FADE of its life, then falling to 0).
float MatterDebris_Alpha(const MatterParticle *particle);
// Defer the cutting of a break's removed matter, grid `taken`, by `job` to a later matter update, with a copy of the
// `context_bytes` bytes at `context` (the breaking kind's own data for making the pieces). True when kept (the store
// then owns the grid); false when the list is full or memory runs out (the caller cuts it up now).
bool MatterDebris_DeferFragments(MatterDebrisStore *matter, MatterGridId taken, const MatterFragmentJob *job,
                                 const void *context, size_t context_bytes);
// Take the oldest deferred break that is ready (deferred in an earlier frame than this one) into *out: true while there
// is one. The caller then owns its grid and `context` and must pass them on or free them (MatterDebris_FreePending).
bool MatterDebris_TakeReadyFragments(MatterDebrisStore *matter, MatterPendingFragments *out);
// Free one taken record's context and release its grid.
void MatterDebris_FreePending(MatterPendingFragments *pending);
// Finish one taken deferred break: cut its grid into fragments through `sink` (the break's sink, built from the saved
// context, without `defer`), free the record (its context must not be used afterwards), then enter the debris bodies
// that were made in the ring of `matter`. Shared by the 3D and 2D worlds' MatterXxx_FinishPending.
void MatterDebris_FinishFragments(MatterDebrisStore *matter, MatterPendingFragments *pending, const MatterBreakSink *sink);
// Free every deferred break (a world being destroyed): their contexts and grids.
void MatterDebris_ClearPending(MatterDebrisStore *matter);
// Keep the deferred breaks' grids through the grid store's collection (between MatterGrid_BeginCollect and
// MatterGrid_EndCollect).
void MatterDebris_MarkPending(const MatterDebrisStore *matter);
#endif // MATTER_DEBRIS_H
