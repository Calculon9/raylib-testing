/**********************************************************************************************
*
WORLD 3D MODULE
*
The simulation of a 3D world (the 3D counterpart of the 2D step in world.c). A 3D world is a world like any other
(World2d: its grid, frame, placement, flags, mode and components), whose kind is WORLD_KIND_3D; its rigid bodies
(physics/body3d.h) and their solver state live in its World3d (World2d.world3d). So every universe operation (draw
order, visibility, pause, the World Manager, saving the world itself) works on it unchanged, and the step, the
drawing and the bodies dispatch on the kind.
*
THE WORLD AROUND THE BODIES (all static, from the world's own grid, world-local units, z up):
  - the floor: the plane z = 0 under the whole grid;
  - the walls: the grid's border, as four upright planes of unlimited height (bodies stay in their world);
  - blocks: every solid cell (tile behaviour SOLID) and every absent cell is a block one cell across and
    WORLD3D_BLOCK_HEIGHT tall standing on the floor (absent cells are solid in the 2D engine too). A block face that
    meets another block (or the border) is inside the solid and never pushes, so a body slides across a row of
    blocks without catching on the seams.
  Gravity is (0, world->gravity, -world->height_gravity): the 2D world's in-plane pull and its height pull, which in
  3D is simply the pull along -z.
*
THE STEP (fixed, WORLD3D_FIXED_STEP; a frame runs as many steps as its time allows, at most WORLD3D_MAX_STEPS)
follows the 2D solver's structure (world/contact_cache.h, whose settings it shares, ContactSolverConfig_Default):
  1. gravity into the velocities;
  2. detect: contacts of every body with the floor, walls and blocks, and of every overlapping pair, each with a
     key naming the pair and the feature (which corner) so it can be matched next step;
  3. warm start: each contact starts from the impulses its key carried last step;
  4. velocity iterations: sequential impulses, the accumulated normal impulse clamped at >= 0, friction along two
     tangents clamped to the Coulomb cone, bounce only above the restitution threshold;
  5. position iterations (NGS, as in 2D): overlap removed by moving bodies, tracked by projection, never by adding
     speed;
  6. integrate positions and orientations, and store the impulses for the next step's warm start.
Collision (first version): sphere against sphere, plane and box; a box by its corners against planes and boxes (each
corner inside the other shape is a contact), so a box resting on a face has four contacts. Edge-to-edge contacts
between boxes are not found yet (box hulls and full contact manifolds come next).
*
**********************************************************************************************/
#ifndef WORLD3D_H
#define WORLD3D_H

#include <stdbool.h>
#include <stdint.h>
#include "physics/body3d.h"
#include "world/contact_cache.h" // ContactSolverConfig (the settings shared with the 2D solver)
#include "math/coordinate_space.h" // Space2d (the grid the static world is built from)

struct World2d;

#define WORLD3D_FIXED_STEP (1.0f / 60.0f) // Seconds per step
#define WORLD3D_MAX_STEPS 4               // Steps one frame may run (a slower frame runs the world slower)
#define WORLD3D_BLOCK_HEIGHT 1.0f         // Height of a solid or absent cell's block (world-local units)
#define WORLD3D_MAX_BODIES 4096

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

// One stored impulse set for warm starting (key 0 = empty slot).
typedef struct World3dWarm
{
    uint64_t key;
    float lambda_n, lambda_t1, lambda_t2;
} World3dWarm;

typedef struct World3d
{
    Body3d *bodies;
    int body_count;
    int body_capacity;
    Contact3d *contacts;
    int contact_count;
    int contact_capacity;
    World3dWarm *warm;         // Open-addressed table (power of two), rebuilt each step
    int warm_capacity;
    int warm_log2;
    Basis3d *inv_inertia;      // Per body, for this step: world-space inverse inertia
    Vector3d *position_delta;  // Per body, for this step: the position phase's correction
    int scratch_capacity;
    float accumulator;         // Seconds of simulation owed (less than one step after a frame)
    float restitution;         // The static world's material (floor, walls and blocks)
    float friction;
    ContactSolverConfig config;
    int warm_hits;             // Last step: contacts that found last step's impulses (of contact_count)
} World3d;

// Make `world` a 3D world: its kind becomes WORLD_KIND_3D and it gets an empty World3d. Its 2D entities (if any)
// are left alone and no longer simulated. False (world unchanged) when it is already 3D, is the root world, or memory
// runs out.
bool World3d_AttachToWorld(struct World2d *world);

// Release a world's World3d (safe when it has none). Called by DestroyWorld.
void World3d_Destroy(struct World3d **world3d);

// Whether cell (col, row) of a 3D world's grid stands as a block (see the module comment): absent, solid, or outside
// the grid (so a block face against the border counts as inside the solid).
bool World3d_IsBlockCell(const Space2d *space, int col, int row);

// Add a body; returns its index or -1 when the world is full or memory runs out.
int World3d_AddBody(World3d *world3d, const Body3d *body);

// Advance a 3D world by a frame of `frame_dt` seconds in fixed steps (see the module comment). Its static
// surroundings and gravity come from `world` (the World2d that owns it).
void World3d_Update(struct World2d *world, float frame_dt);

#endif // WORLD3D_H
