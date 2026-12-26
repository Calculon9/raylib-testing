/**********************************************************************************************
*
WORLD 2D MODULE
*
The container of a 2D world: the kind-neutral `World` (world/world.h) followed by what only the 2D / 2.5D engine
needs: the world's entities, the contact cache and solver state, the sleep passes' scratch and the spatial map. The 3D
counterpart is World3d (world/world3d.h). The per-frame step is World2d_Update (world2d.c); detection, the solver and the
sleep passes are in world2d_physics.c, world2d_contacts.c, world2d_contact_solver.c and world2d_sleep_wake.c.
*
**********************************************************************************************/
#ifndef WORLD2D_H
#define WORLD2D_H
#include "world/world.h"
#include "world/cell_occupancy.h" // CellOccupancy (World2d.cell_occupancy)
#include "world/contact_cache.h" // ContactCache (pure; the per-frame solver is in world2d_contact_solver.c)
#include "world/contact_persist.h" // ContactPersist (pure, header-only): which pairs touched on recent frames
#include "world/sleep_wake.h" // Static sleepers and event waking (pure; the per-frame passes are in world2d_sleep_wake.c)

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef enum
{
    CMD_CLEAR_BODY_FLAG,
    CMD_SET_BODY_FLAG,
    CMD_DELETE_BODY,
} WorldCmdType;

typedef struct World2d
{
    World base; // MUST be first: the kind-neutral part (see world/world.h); base.kind is always WORLD_KIND_2D
    LArray bodies;               // The 2D bodies (Body2d) of this world
    LArray collisions;
    LArray hit_events;            // HitEvent queue: filled by contact detection, drained by DamageSystem_Update before the solve.
    ContactCache contact_cache;   // Cached contacts + warm-start table (detect emits, solve iterates); rebuilt every tick.
    ContactPersist contact_persist; // Pairs that touched on recent frames (new / gone contact detection for sleepers); persists across ticks.
    SleepWakeScratch sleep_wake_scratch; // Wake-pass id lists (reused every tick).
    CellOccupancy cell_occupancy; // Sparse per-cell entity lists (occupied cells only); rebuilt every tick and by RefreshWorldSpatialMap.
    FlatMapInt resolved_collisions;
    LArray scheduled_world_cmds;
    // The debris of its 2D matter entities (world/matter_debris.h: particles, debris entities, this update's hits),
    // made on first use by MatterDebris_ForWorld (heap) and freed with the world; NULL until then. A 3D world's is in its
    // World3d.
    struct MatterDebrisStore *matter2d;
} World2d;

typedef struct
{
    WorldCmdType type;
    EntityId target_id;
    int payload_value;   // Reuse this slot for flags, statuses, etc.
    int interval_frames; // How often to run it (e.g., 60 for once per 60 frames)
    int run_count;       // Counts down or up to track the elapsed frames
    int run_limit;
    int frame_count;
    int initial_frame_delay;
    bool active; // Can toggle this schedule on or off
} WorldCommand;

typedef struct AxisIntersectionRange2d
{
    Vector2d start; // The 2D world coordinate where the overlap begins
    Vector2d end;   // The 2D world coordinate where the overlap ends
} AxisIntersectionRange2d;

typedef struct CollisionResult_SAT
{
    Polar2d u_unit_axis;          // normalized vector representing one of the potential separating axes (the "u" axis of entity A)
    Polar2d v_unit_axis;          // normalized vector representing one of the potential separating axes (the "v" axis of entity A)
    Polar2d separating_unit_axis; // either u_unit_axis or v_unit_axis, depending on which has the least penetration (smallest overlap distance)
    Matrix2x2 collision_box;      // The collision box of the two objects
    Vector2d collision_normal;     // Unit normal directed from entity A towards entity B
    Vector2d contact_point;        // World-space point where the impulse is applied
    float penetration_depth;      // How much the objects are overlapping along the separating_unit_axis (the smaller this value, the less deep the collision is, and the easier it will be to resolve)
    Body2d *entity_a;
    Body2d *entity_b;
    Body2d *penetrating_entity; // The entity that is actually penetrating the other
    bool is_colliding;
} CollisionResult_SAT;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
void World2d_Update(World2d *world, float delta_time);
EntityId World2d_AddBody(World2d *world, Body2d *object, EntityId parent_id);

#endif
