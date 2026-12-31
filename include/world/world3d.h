/**********************************************************************************************
*
WORLD 3D MODULE
*
The container and simulation of a 3D world (the 3D counterpart of World2d and its step in world2d.c). A 3D world is
a world like any other: its first member is the kind-neutral World (world/world.h: grid, frame, placement, flags,
mode), whose kind is WORLD_KIND_3D, followed by its rigid bodies (physics/body3d.h) and their solver state. So every
universe operation (draw order, visibility, pause, the World Manager, saving the world itself) works on it as a World *,
and the step, the drawing and the bodies dispatch on the kind.
*
THE WORLD AROUND THE BODIES (all static, from the world's own grid, world-local units, z up):
  - the floor: the plane z = 0 under the whole grid;
  - the walls: the grid's border, as four upright planes of unlimited height (bodies stay in their world), and every
    absent cell, which is outside the world: a wall column of unlimited height along the footprint
    (World3d_IsFootprintWall), as absent cells are walls in a 2D world;
  - the volume: the world's cells as a matter grid of one cell per unit, columns x rows x layers (world3d_volume.c).
    Its layer 0 mirrors the 2D grid's solid cells (tile behaviour SOLID), a block one cell across and
    WORLD3D_BLOCK_HEIGHT tall standing on the floor; the layers above are its own. Bodies collide with its chunks'
    collision boxes, whose faces against other matter, the floor, the border or a footprint wall are closed and never
    push, so a body slides across a row of blocks without catching on the seams. The top is open (no ceiling).
  Gravity is (gravity_x, world->gravity, -world->height_gravity): the 2D world's in-plane pull and its height pull, which
  in 3D is simply the pull along -z, with the 3D world's own sideways x pull in front (default 0).
*
THE STEP (fixed, WORLD3D_FIXED_STEP; a frame runs as many steps as its time allows, at most WORLD3D_MAX_STEPS)
follows the 2D solver's structure (world/contact_cache.h, whose settings it shares, ContactSolverConfig_Default):
  1. gravity into the awake bodies' velocities;
  2. detect: contacts of every body with the floor, walls and blocks, and of every overlapping pair (sleepers
     included, so their support is known), each with a key naming the pair and the feature so it can be matched next
     step. A broad phase (sort and sweep along x or y, World3d.sweep) finds the pairs whose bounding spheres are near,
     so detection costs about the bodies plus their near pairs rather than every pair; the pairs are tested in the
     same order as testing every pair would, so the results are the same;
  3. wake (the 2D engine's events, island-wide here): a sleeper touched by an awake body, embedded deeper than the
     wake depth, or left touching nothing (its support lost) wakes;
  4. touch events: a touch (a body against another body, the floor, a wall or a block) that starts or ends this step
     is reported with its impact speed (World3d_Events); a sensor body's touches are reported and never solved;
  5. warm start, velocity iterations (sequential impulses, the accumulated normal impulse clamped at >= 0, friction
     along two tangents clamped to the Coulomb cone, bounce only above the restitution threshold) and position
     iterations (NGS, as in 2D) over the contacts with an awake body;
  6. integrate the awake bodies, store the impulses for the next step's warm start, and put islands to sleep: bodies
     joined by contacts sleep together once every one of them has been slow for the shared time to sleep
     (BODY2D_TIME_TO_SLEEP).
COLLISION: sphere against sphere, planes, boxes, hulls and convex pieces (closest point); a solid's corners against
planes; and any two of box, hull, convex piece and block as convex polyhedra by separating axes (every face normal of each and the cross
products of their edge directions). On a face axis the incident face is clipped to the reference face and reduced to
at most four contacts (the deepest, the furthest from it, and the two that span the widest area); on an edge axis
the closest points of the two edges give one contact. A body collides piece by piece (body3d.h: up to
BODY3D_MAX_PIECES spheres, boxes and hulls): every pair of pieces whose bounding spheres meet is tested as above, and a
contact's key names both pieces, so warm starting follows each piece while a touch event stays one per pair of bodies.
*
**********************************************************************************************/
#ifndef WORLD3D_H
#define WORLD3D_H

#include <stdbool.h>
#include <stdint.h>
#include "physics/body3d.h"
#include "world/world.h" // World (the kind-neutral base of the container)
#include "world/contact_cache.h" // ContactSolverConfig (the settings shared with the 2D solver)
#include "math/coordinate_space.h" // Space2d (the grid the static world is built from)
#include "world/world_growth.h" // MAX_WORLD_GRID_DIMENSION (the z resolution's limit, as the grid's)
#include "collections/linear_array.h" // LArray (bodies, contacts, touches, events)
#include "entities/entity_components.h" // EntityComponentType (the body side of component lifecycles)
#include "physics/matter_grid.h" // MatterGrid (the world's volume)
#include "world/matter_debris.h" // MatterDebrisStore (the destructible matter bodies' particles, debris and hits)

struct Universe;

#define WORLD3D_FIXED_STEP (1.0f / 60.0f) // Seconds per step
#define WORLD3D_MAX_STEPS 4               // Steps one frame may run (a slower frame runs the world slower)
#define WORLD3D_BLOCK_HEIGHT 1.0f         // Height of a solid or absent cell's block (world-local units)
#define WORLD3D_MAX_BODIES 4096
// A body is slow enough to sleep below this speed (units / s): the fastest any point of it moves, its linear speed plus its
// angular speed times how far its points reach from its centre, so a big body that turns a little and a tiny piece that
// spins fast are judged by the same thing, how far their surface moves. Lower than the 2D engine's 0.6 units / s: a 3D
// body rolls and topples, and a ball rolling at half a cell a second must not freeze mid-roll.
#define WORLD3D_SLEEP_SPEED 0.05f
// A pair's contacts are brought up to date and used again, not detected afresh, while the bodies have moved relative to each
// other by less than this since they were detected (world-local units; see CONTACT REUSE in world3d.c). A turn counts as
// the angle times how far the body's points reach, so a large body that turns a little is held to the same distance.
#define WORLD3D_RECYCLE_TOLERANCE 0.01f
// The most steps in a row a pair's contacts are brought up to date, before they are detected afresh. A new touch point
// that opens up within the tolerance (another corner of a face coming into contact) is found then, at the latest.
#define WORLD3D_RECYCLE_MAX_STEPS 16
// SETTLED ISLANDS. The velocity passes stop early for an island (bodies joined by solved contacts) once a whole pass
// changes no contact of it by more than WORLD3D_SOLVER_SETTLE_SPEED (units / s of relative speed), after at least
// WORLD3D_SOLVER_MIN_PASSES passes. Islands share no moving body, so stopping one does not change the others. A busy
// island (a tall stack still being held up) gets every pass; a settled part of a pile stops after a few.
#define WORLD3D_SOLVER_MIN_PASSES 2
#define WORLD3D_SOLVER_SETTLE_SPEED 0.00001f

// One contact of a step: body A against body B, or against the static world (body_b < 0).
typedef struct Contact3d
{
    int body_a;
    int body_b;           // -1: the floor, a wall or a block
    Vector3d normal;      // Unit; from B toward A: a positive impulse pushes A along it and B against it
    Vector3d point;       // World-local
    Vector3d arm_a, arm_b; // point minus each body's centre
    Vector3d tangent1, tangent2; // Unit, at right angles to the normal and to each other
    float depth0;         // Overlap at detection (> 0)
    float mass_n, mass_t1, mass_t2; // 1 / effective mass along the normal and tangents (0 = unusable)
    float bias;           // Separating speed asked for by restitution (>= 0)
    float lambda_n, lambda_t1, lambda_t2; // Accumulated impulses
    float friction;       // Combined coefficient
    uint64_t key;         // Pair and feature (never 0)
} Contact3d;

// SOLVER BODIES AND ROWS. The velocity passes (world3d_solver.c) touch each contact's two bodies many times a step, so
// they work on copies packed for them: World3dSolverBody holds only what they read and write, one per body (the same
// index) plus one for the static world after them, and World3dContactRows holds each solved contact's three rows (normal,
// then the two tangents) worked out once a step. For a row along direction d, `ang` is r x d (r the contact's arm) and
// `turn` is the body's inverse inertia times it: the row's relative speed is d . (v_a - v_b) + ang_a . w_a - ang_b . w_b,
// and an impulse j changes v_a by d * inv_mass_a * j and w_a by turn_a * j. A body that is not solved (static, held,
// asleep) has a zero inverse mass and inertia there, so it keeps its velocity (which still counts, as a rotor's surface
// does).
typedef struct World3dSolverBody
{
    Vector3d linear_velocity;
    Vector3d angular_velocity;
    float inv_mass;      // 0 when the body is not solved this step
    Basis3d inv_inertia; // World-space; zero when the body is not solved this step
} World3dSolverBody;
typedef struct World3dContactRows
{
    int body_a, body_b;            // Indices into World3d.solver_bodies (the static world is the one after the bodies)
    int island;                    // The contact's island this step (SETTLED ISLANDS): its root body's index
    Vector3d ang_a[3], ang_b[3];   // r x d for each row (normal, tangent 1, tangent 2)
    Vector3d turn_a[3], turn_b[3]; // Inverse inertia times ang, for each row
} World3dContactRows;
// A resting pair's contacts kept for the next step (World3d.resting): the pair (as World3d.pairs), the two bodies' ids
// and poses when they were detected, and where its contacts are in resting_contacts.
typedef struct World3dRestingPair
{
    uint64_t pair;
    EntityId id_a, id_b;
    uint64_t shape_a, shape_b; // What else each body's contacts depend on (its pieces, flags, cells), hashed
    Vector3d position_a, position_b;
    Quaternion3d orientation_a, orientation_b;
    int first, count;
    int recycled; // Steps in a row these contacts have been brought up to date and used again, not detected afresh
} World3dRestingPair;
// One stored impulse set for warm starting (key 0 = empty slot).
typedef struct World3dWarm
{
    uint64_t key;
    float lambda_n, lambda_t1, lambda_t2;
} World3dWarm;

// What a body touches in a touch event.
typedef enum World3dTouchKind
{
    WORLD3D_TOUCH_BODY = 1, // Another body (`other` is its index)
    WORLD3D_TOUCH_FLOOR,    // The floor (`other` 0)
    WORLD3D_TOUCH_WALL,     // A border wall (`other` 0 .. 3: -x, +x, -y, +y)
    WORLD3D_TOUCH_BLOCK     // A block (`other` is its cell index)
} World3dTouchKind;

// A touch that began or ended during the last World3d_Update (over all of its steps).
typedef struct World3dEvent
{
    bool begin;            // true: began; false: ended
    int body;              // The body (for a body pair, the lower index)
    World3dTouchKind kind; // What it touches
    int other;             // See World3dTouchKind
    float impact_speed;    // Begin: the fastest closing speed at the touch (>= 0); end: 0
    Vector3d point;        // Begin: a contact point (world-local); end: zero
    Vector3d normal;       // Begin: the contact normal, from the other side toward `body`; end: zero
    bool sensor;           // Either side is a sensor (the touch was reported but not pushed apart). The indices are
                           // the bodies' at the update: a removal renumbers bodies, so read the events before removing.
} World3dEvent;

// One body's extent along the broad phase's sweep axis (its bounding sphere's), kept in order of `min` between steps.
typedef struct World3dSweepEntry
{
    float min;
    float max;
    float reach; // Its bounding radius (a hair over), the half width of the interval
    int body;
} World3dSweepEntry;

typedef struct World3d
{
    World base;                // MUST be first: the kind-neutral part (world/world.h); base.kind is always WORLD_KIND_3D
    LArray bodies;             // Body3d (World3d_Bodies / World3d_BodyCount)
    LArray contacts;           // Contact3d, this step's: [0, active_count) solved, the rest only detected
    int active_count;
    LArray touches;            // uint64_t: this step's touches (contact keys without their feature), sorted
    LArray touches_previous;   // uint64_t: last step's
    LArray events;             // World3dEvent: the touch events of the last World3d_Update
    int steps_last_update;     // Fixed steps the last World3d_Update ran (0 when it ran none)
    World3dWarm *warm;         // Open-addressed table (power of two), rebuilt each step
    int warm_capacity;
    int warm_log2;
    Basis3d *inv_inertia;      // Per body, for this step: world-space inverse inertia
    Vector3d *position_delta;  // Per body, for this step: the position phase's correction
    int *island;               // Per body, for this step: union-find parent (sleeping islands)
    uint64_t *shape_key;       // Per body, for this step: its ShapeKey (taken once, for every entry it is in)
    World3dSolverBody *solver_bodies; // Per body plus one for the static world (scratch_capacity + 1), for the velocity passes
    float *island_change;      // Per body, for the velocity passes: at an island's root, its largest change this pass
                               // (relative speed); below 0 once the island has settled (SETTLED ISLANDS)
    int scratch_capacity;      // Of the per-body arrays above, which grow together
    LArray contact_rows;       // World3dContactRows: the solved contacts' rows, in the order of `contacts`
    float accumulator;         // Seconds of simulation owed (less than one step after a frame)
    float restitution;         // The static world's restitution (floor, walls and blocks)
    float friction;
    ContactSolverConfig config;
    int warm_hits;             // Last step: contacts that found last step's impulses (of contact_count)
    // Broad phase (sort and sweep, see the step's detection): every body's extent along one axis, kept sorted from step
    // to step (bodies move little, so re-sorting is nearly linear), and this step's candidate pairs.
    World3dSweepEntry *sweep;
    int sweep_count;           // Bodies the order holds (a different body count rebuilds it)
    int sweep_capacity;
    int sweep_axis;            // 0: x, 1: y (whichever the bodies spread along more)
    LArray pairs;              // uint64_t: (lower index << 32) | higher index, sorted
    // Resting pairs (neither body awake and dynamic) are not detected again while both stay exactly where they were:
    // their contacts of the last step are reused (World3dRestingPair, sorted by pair as `pairs` is). Built afresh each
    // step into the `_next` arrays, which then swap with these.
    LArray resting;            // World3dRestingPair
    LArray resting_contacts;   // Contact3d: each resting pair's contacts, at its `first`
    LArray resting_next;
    LArray resting_contacts_next;
    // SEAMS (world3d_seams.c): which faces of the static bodies' pieces lie against other static pieces or the floor
    // (CLOSED, as a block's face against another block), found once per static layout and kept across steps.
    int *seam_first;           // Per body: the index in seam_masks of its first piece's closed faces, or -1 (none closed)
    int seam_capacity;         // Of seam_first
    LArray seam_masks;         // uint64_t: per piece of a body with closed faces, bit f set when its face f is closed
    uint64_t seam_key;         // The static layout the masks were found for
    int seam_body_count;       // Bodies when they were found
    bool seam_valid;           // Whether the masks are for this world's bodies (false: not found yet, or out of memory)
    // Vertical placement in root units (the xy placement is the world's 2D basis and origin). See
    // World3d_LocalToRootMatrix. Set only through World3d_SetOriginZ / World3d_SetScaleZ.
    float origin_z;            // Root height of local z = 0 (negative: sunken below the root floor); default 0
    float scale_z;             // Multiplier on |basis u| for heights (effective z scale = |u| * scale_z); default 1
    float gravity_x;           // The x component of this world's gravity (the 2D world has none); default 0. Set only through World3d_SetGravityX
    MatterGridId volume;       // The world's cells as a volume (world3d_volume.c): layer 0 mirrors the 2D grid's solid cells,
                               // the layers above are its own. Made and kept up to date by World3d_SyncVolume
    unsigned int volume_cells_revision; // The 2D grid's revision (Space2d.revision) layer 0 was mirrored from
    int layers;                // The grid's z resolution: how many cells tall the world is, from the floor up (local z 0 .. layers). The top is open: it bounds nothing physically. Set only through World3d_SetLayers
    struct FluidSpillStore *spills; // Liquid let out into the world, in its volume's cells (world/fluid_spill.h); NULL until the first spill. Saved as "spills"
    MatterDebrisStore *matter; // Debris particles, debris bodies and the destruction step's hits (world/matter_debris.h). Heap, made by World3d_Create (it is far larger than the rest of the world, and worlds sit in the universe's slot array by value)
} World3d;
// The limits World3d_SetScaleZ clamps to (a z scale outside them is not a sensible placement).
#define WORLD3D_SCALE_Z_MIN 0.01f
#define WORLD3D_SCALE_Z_MAX 100.0f
// The default vertical placement (origin at the root floor, heights scaled as the x axis is).
#define WORLD3D_ORIGIN_Z_DEFAULT 0.0f
#define WORLD3D_SCALE_Z_DEFAULT 1.0f
// The x gravity's default (none) and the magnitude World3d_SetGravityX clamps to (a pull beyond it is not a sensible world).
#define WORLD3D_GRAVITY_X_DEFAULT 0.0f
#define WORLD3D_GRAVITY_X_MAX 1000.0f
// The z resolution's default and largest value (cells), the same limit as a grid's columns and rows (world_growth.h).
#define WORLD3D_LAYERS_DEFAULT 5
#define WORLD3D_LAYERS_MAX MAX_WORLD_GRID_DIMENSION

// A 3D world's bodies as an array (valid until a body is added or removed), and how many there are.
static inline Body3d *World3d_Bodies(const World3d *world3d)
{
    return (Body3d *)world3d->bodies.items;
}
static inline int World3d_BodyCount(const World3d *world3d)
{
    return world3d->bodies.count;
}

// Initialise `out_world` as a new, empty 3D world on `space_obj`: the kind-neutral part (World_InitCommon: id, ancestry,
// flags, gravity, container friction and restitution) and the engine (bodies, solver settings, matter store, default vertical placement).
// `parent_world_id` is the hosting world (INVALID_ENTITY_ID for a root-level world). False (nothing kept) when the id or the
// memory cannot be had.
bool World3d_Create(GridSpace2d space_obj, float gravity, struct Universe *universe, EntityId parent_world_id,
                    World3d *out_world);
// Set up the engine part of a 3D world whose base is already filled in (the static world's friction and restitution are read from
// base.grid_space.object): solver settings, empty body and contact lists, the matter store and the default vertical
// placement. World3d_Create calls it; headless tests and benchmarks that build a world without a universe call it on a zeroed
// World3d. False when memory runs out. World3d_Destroy releases what it made.
bool World3d_InitEngine(World3d *world);
// Release everything a 3D world owns (bodies and their ids, solver storage, matter store, grid cells) and clear it.
// Safe on NULL.
void World3d_Destroy(World3d *world);


// Add a body as it is (its id unregistered); returns its index or -1 when the world is full or memory runs out. For
// bodies with no identity (headless tests); everything else uses World3d_SpawnBody or World3d_AddBodyWithId.
int World3d_AddBody(World3d *world3d, const Body3d *body);

// Add a body to the 3D world `world` under the already allocated entity id `id` (components may already be attached
// to it, as the loader does) and record its location in the registry. Returns `id`, or INVALID_ENTITY_ID (the id is
// then left as it was) when the world is not 3D, is full, or memory runs out.
EntityId World3d_AddBodyWithId(World3d *world, const Body3d *body, EntityId id);

// Allocate an entity id for a new body and add it (World3d_AddBodyWithId). Returns the id, or INVALID_ENTITY_ID
// (nothing allocated) on failure.
EntityId World3d_SpawnBody(World3d *world, const Body3d *body);

// The body named by entity id `id`, or NULL when it is not a live 3D body. `out_world` (may be NULL) receives its world.
// The pointer is valid until a body is added to or removed from that world. The shorthand for Universe_GetBody3d on
// G_Universe (there is only the one universe) for code that wants the world's pointer rather than its id.
Body3d *World3d_GetBody(EntityId id, World3d **out_world);
// The 3D body named by entity id `entity_id` in universe `u`, or NULL when it is not a live 3D body; the 3D twin of
// Universe_GetBody2d (same argument order). `world_id_out` (may be NULL) receives the id of its world. The pointer is
// valid until a body is added to or removed from that world.
Body3d *Universe_GetBody3d(const struct Universe *u, EntityId entity_id, EntityId *world_id_out);

// Remove a body and release its id (and so its components). The last body takes its place (its registry location is
// updated), and the warm starts and touch records are cleared, as their keys name body indices. False when `id` is not
// a 3D body.
bool World3d_RemoveBody(EntityId id);

// Take a body out of its world as World3d_RemoveBody does, but keep its id allocated (and so its components), with no
// location, for it to live on elsewhere (a move to another world). The body is copied to `out_body` (may be NULL)
// first. False when `id` is not a 3D body.
bool World3d_DetachBody(EntityId id, Body3d *out_body);

// The body side of a component's lifecycle (entity_registry.h: EntityLifecycle_Apply*Component for a 2D body):
// what attaching or removing a component of `type` does to the body itself. Only a PORTAL changes one: it makes the
// body a sensor and, with its lock_position, holds it in place (no inverse mass or inertia, its mass kept); removing
// it undoes both. The registry calls these when it attaches to or removes from a located body.
void World3d_ApplyAttachedComponent(Body3d *body, EntityComponentType type, const void *component_data);
void World3d_ApplyDetachedComponent(Body3d *body, EntityComponentType type);
// Apply the attach effects of every component the body's id already has (World3d_AddBodyWithId does, and so does
// anything that makes a body again from its params).
void World3d_ApplyAttachedComponents(Body3d *body);

// Advance a 3D world by a frame of `frame_dt` seconds in fixed steps (see the module comment). Its static
// surroundings and gravity come from `world` (its own base).
void World3d_Update(World3d *world, float frame_dt);

// A world's local-to-root placement as a 4x4 (z up): its 2D affine matrix for x and y, and heights scaled by the length
// of its x axis times the world's scale_z (with the default 1, one local unit of height spans as many root units as one
// local unit across, as the 2D view scales heights), then raised by its origin_z. The one placement rule shared by the
// 3D drawing and 3D picking.
Matrix4x4 World3d_LocalToRootMatrix(const World3d *world);
// The same for a world of either kind: a 2D world has no z origin or z multiplier, so it takes the defaults (heights
// scale as its x axis does, from the root floor). For code that works on 2D bodies and 3D bodies alike (the transform tool).
Matrix4x4 World_LocalToRootMatrix(const World *world);
// A root-space ray in a world's local space (the placement above inverted); for a world of either kind. See World3d_RayToLocal.
bool World_RayToLocal(const World *world, Ray3d source_ray, Ray3d *out_local);
// Set a 3D world's root height of local z = 0 (origin_z: any finite value; a non-finite one is ignored). False when
// the world is not 3D or the value was refused.
bool World3d_SetOriginZ(World3d *world, float origin_z);
// Set a 3D world's z scale multiplier, clamped to [WORLD3D_SCALE_Z_MIN, WORLD3D_SCALE_Z_MAX] (a non-finite value is
// refused). False when the world is not 3D or the value was refused.
bool World3d_SetScaleZ(World3d *world, float scale_z);
// Clamp a requested z scale into the allowed range (non-finite -> the default). For callers that hold the value
// before a world exists (creation params, the scene loader's validation).
float World3d_ClampScaleZ(float scale_z);
// Set a 3D world's x gravity, clamped to +-WORLD3D_GRAVITY_X_MAX (a non-finite value is refused). False when the world is
// not 3D or the value was refused.
bool World3d_SetGravityX(World3d *world, float gravity_x);
// Clamp a requested x gravity into the allowed range (non-finite -> the default). For callers that hold the value before a
// world exists (creation params, the scene loader's validation).
float World3d_ClampGravityX(float gravity_x);
// The world's pull as a vector: its own x component, the 2D world's in-plane pull along +y, and the height pull, which
// in 3D is along -z.
Vector3d World3d_Gravity(const World3d *world);
// Set a 3D world's z resolution (cells), clamped to [1, WORLD3D_LAYERS_MAX]. False when the world is not 3D.
bool World3d_SetLayers(World3d *world, int layers);
// Clamp a requested z resolution into the allowed range. For callers that hold the value before a world exists.
int World3d_ClampLayers(int layers);

// The first body the ray `ray` (world-local; its direction need not be unit) passes into, at origin + t * direction
// with t >= 0: returns its index and writes t, or -1 when it misses every body. Bodies lacking any status bit of
// `required_status` are passed through (0: none are). Sphere: the quadratic; box and hull: the ray clipped by each
// face plane of the prism.
int World3d_RayCast(const World3d *world3d, Ray3d ray, EntityStatusFlags required_status, float *out_t);
// As World3d_RayCast, passing through the body at index `skip_index` (-1: none), for a ray that starts at or looks past
// a body of its own (an aim ray, which must not hit its shooter).
int World3d_RayCastExcept(const World3d *world3d, Ray3d ray, EntityStatusFlags required_status, int skip_index, float *out_t);
// The piece of `body` the ray `ray` (world-local) first passes into: its index with t written to *out_t (may be NULL),
// or -1 when it misses every piece. The same tests as World3d_RayCast, which uses it.
int World3d_RayCastPieces(const Body3d *body, Ray3d ray, float *out_t);

// Free the shared convex solids (physics/body3d.h) that no body of any 3D world in `u` uses any more, when enough have
// been made since the last time for it to be worth it. Call only where nothing else holds a solid's id: at the scene
// service point, with the command queue empty.
void World3d_CollectConvexSolids(const struct Universe *u);

// Where the ray `ray` (world-local; its direction need not be unit) first meets the static world's walls or blocks
// (see the module comment; not the floor) within origin + t * direction for 0 <= t <= max_t: true with *out_t set, or
// false when it meets neither. A ray starting inside a block meets it at t = 0. The blocks are walked cell by cell along
// the ray (a grid traversal), so its cost is the cells it crosses, not the grid's size.
bool World3d_RayCastStatic(const World3d *world, Ray3d ray, float max_t, float *out_t);

// A source-space ray (Camera_ScreenRay) in `world`'s local space. The direction is not renormalised, so origin +
// t * direction is the same point in both spaces for every t. False when the world's placement cannot be inverted.
bool World3d_RayToLocal(const World3d *world, Ray3d source_ray, Ray3d *out_local);

// The nearest body under a source-space ray in the visible 3D worlds (sensors included, so they can be selected): its
// id, with the ray's t at the hit; INVALID_ENTITY_ID when the ray meets none. Works in both views (a flat camera
// gives a straight-down ray).
EntityId World3d_PickBody(const struct Universe *u, Ray3d source_ray, float *out_t);
// The nearest ALIVE and SELECTABLE body of one 3D world under `local_ray` (already in the world's local space, see
// World3d_RayToLocal): its id with the ray's t, or INVALID_ENTITY_ID (and *out_t untouched) when the ray meets none.
// The per-world part of World3d_PickBody, so a caller that also casts at the grid inverts the placement once.
EntityId World3d_PickBodyInWorld(const World3d *world, Ray3d local_ray, float *out_t);
// THE WORLD VOLUME (world3d_volume.c). Bring `world`'s volume up to date with its 2D grid and layers (made again at a new
// size, layer 0 mirrored again when the cells changed); cheap when nothing changed. Called once a frame for every 3D
// world and at the start of every World3d_Update.
void World3d_SyncVolume(World3d *world);
// The world's volume (NULL before its first World3d_SyncVolume or without memory): one cell per world-local unit, its
// cell (0, 0, 0) at the grid's corner on the floor, so a cell's lattice position is its column, row and layer.
MatterGrid *World3d_Volume(const World3d *world);
// The height of the volume's highest cell holding matter (world-local units; 0 when it holds none).
float World3d_VolumeTop(const World3d *world);
// Release the volume (World3d_Destroy).
void World3d_ReleaseVolume(World3d *world);
// The volume material of a 2D tile type (tile type + 1, so 0 stays empty), and the tile type of a volume material.
int World3d_MaterialOfTile(int tile_type);
int World3d_TileOfMaterial(int material);
// Whether cell (col, row) is outside the world: beyond the grid, or absent. Such a cell is a wall of unlimited height
// along the footprint, as the grid's edge is (absent cells are walls in a 2D world too).
bool World3d_IsFootprintWall(const Space2d *space, int col, int row);
// Whether cell (col, row) holds a block on the floor layer: present and solid (the cells layer 0 of the volume mirrors).
// The one definition shared by the volume's layer 0 and the cell picking (World3d_RayCastGrid).
bool World3d_IsDrawnBlock(const Space2d *space, int col, int row);
// Where a ray meets a 3D world's picking surface: the floor and the drawn blocks. `col` and `row` are the grid-relative
// cell the ray entered (a block's top, side or a floor hit all name that block's own cell).
// What a ray meets of a 3D world's volume (World3d_PickVolumeCell), in the volume's cells (x a column, y a row, z a
// layer; World3d_Volume): the cell it meets and the empty cell in front of the face it meets, where a new cell goes.
typedef struct World3dCellPick
{
    float t;
    bool on_floor;  // It met the floor (no cell): `hit` is unset and `place` is the layer 0 cell on that spot
    int hit[3];     // The cell met (when not on_floor)
    int place[3];   // The cell in front of the face met; may lie outside the grid (beside it, or above the layers)
} World3dCellPick;
// The first cell of `world`'s volume, or the floor over its grid, that a world-local ray (direction need not be unit)
// meets within 0 <= t <= max_t. False on a miss (or without a volume).
bool World3d_PickVolumeCell(const World3d *world, Ray3d ray, float max_t, World3dCellPick *out);
typedef struct World3dGridHit
{
    float t;
    Vector3d point; // The hit in the ray's (local) space
    int col;
    int row;
} World3dGridHit;
// The first thing a world-local ray (direction need not be unit) meets over the grid within 0 <= t <= max_t: the floor
// plane z = 0 over the whole grid rectangle (present cells or not, from either side), or a drawn block standing on it
// (0 <= z <= WORLD3D_BLOCK_HEIGHT), whichever is nearer. The ray may start outside the grid. False (*out untouched) on a
// miss, a null space, an empty grid, a non-finite ray or a negative max_t. The cost is the cells the ray crosses.
bool World3d_RayCastGrid(const Space2d *space, Ray3d ray, float max_t, World3dGridHit *out);
// Relative tolerance on a ray's t when comparing two hits on the same ray (tie-breaks, ground occlusion).
#define WORLD3D_PICK_EPSILON 1e-4f
// True when hit B (t_b, depth_b) beats the current best (t_best, depth_best): a smaller t wins, and when the t values
// agree within WORLD3D_PICK_EPSILON the deeper world wins (equal depth: B, the later world, which draws on top).
bool World3d_HitBeats(float t_b, int depth_b, float t_best, int depth_best);
// True when the ground plane hides a world's hit: the ground is met first (by more than rounding) and the ray there is
// not inside the world's own footprint (a sunken world is seen through its opening). A missing ground hit never hides.
bool World3d_GroundBlocksHit(bool ground_valid, float t_ground, float t_hit, bool ground_xy_in_footprint);

// The touch events of the last World3d_Update (valid until the next one); *out_count receives how many.
const World3dEvent *World3d_Events(const World3d *world3d, int *out_count);

#endif // WORLD3D_H
