/**********************************************************************************************
*
WORLD 3D (PRIVATE)
*
What the 3D world's implementation files share and nothing else may use: src/engine/world/world3d.c (life cycle,
body management, broad phase and the step), world3d_collide.c (collision detection), world3d_solver.c (wake rules,
touch events, the solve and sleep islands) and world3d_raycast.c (ray casts and picking). It mirrors world2d_internal.h for the 2D world. The public API is in
world/world3d.h and is unchanged.
*
* The small helpers are static inline here (rather than one copy per file) so the compiler can still inline them into
* the contact loops of every file.
*
**********************************************************************************************/
#ifndef WORLD3D_INTERNAL_H
#define WORLD3D_INTERNAL_H

#include "world/world3d.h"

#include <math.h>
#include <stdlib.h> // qsort (the broad phase)
#include "common/hash.h"       // Hash_Fnv1a64 (shape keys and the static world's key)
#include "common/log.h"
#include "math/coordinate_space.h" // Space2d, Cell, Cell_IsPresent, CELL_FLAG_SOLID
#include "memory/cmemory.h"
#include "physics/body2d.h"     // BODY2D_TIME_TO_SLEEP (the sleep rule shared with the 2D engine)
#include "world/world.h"
#include "world/world_internal.h"     // World_InitCommon (World3d_Create)
#include "world/world_kind.h"
#include "world/universe.h"           // G_Universe (World3d_GetBody resolves a body's world)
#include "entities/entity_registry.h" // Body ids: allocation, location, release
#include "world/matter_body3d.h"        // MatterBody3d_SurfaceAt (a matter body's grip and bounce per contact)
#include "entities/matter.h"          // MatterComponent (a matter body's cells, which it collides by)
#include "physics/matter_grid.h"      // MatterGrid_ChunkBoxes (the cells' collision boxes)

// Typed views of the World3d arrays (LArray items).
#define BODIES(w) ((Body3d *)(w)->bodies.items)
#define CONTACTS(w) ((Contact3d *)(w)->contacts.items)
#define TOUCHES(list) ((uint64_t *)(list).items)

// Contact key kinds (the top four bits of a key, so a key is never 0). They match World3dTouchKind.
enum
{
    KEY_KIND_PAIR = WORLD3D_TOUCH_BODY,
    KEY_KIND_FLOOR = WORLD3D_TOUCH_FLOOR,
    KEY_KIND_WALL = WORLD3D_TOUCH_WALL,
    KEY_KIND_BLOCK = WORLD3D_TOUCH_BLOCK
};

#define FEATURE_SPHERE 0xFFFFF     // A sphere's single contact (corners of a box or hull against a plane are 0 .. 31)
#define FEATURE_MASK 0x3FFFFFFFull // The feature bits of a key (the low 30: the pieces and the shape feature)

// The key's fields must hold every body index and piece index (see ContactKey3d).
_Static_assert(WORLD3D_MAX_BODIES <= (1 << 12), "contact keys hold body A in 12 bits");
_Static_assert(BODY3D_MAX_PIECES <= (1 << 5), "contact keys hold a piece index in 5 bits");

// A contact key: its kind (4 bits), body A (12, as WORLD3D_MAX_BODIES allows), the other side (18: body B, the wall or
// the cell) and the feature (30: the two pieces, 5 bits each, then 20 for which corner, face point or edge pair). Keys
// depend only on indices, so a contact is matched from step to step while the same feature of the same piece touches
// the same thing; without its feature, a key names the touch of the two bodies (for events), whichever of their pieces
// touch.
static inline uint64_t ContactKey3d(int kind, int body_a, int other, int feature)
{
    return ((uint64_t)kind << 60) | ((uint64_t)(body_a & 0xFFF) << 48) | ((uint64_t)(other & 0x3FFFF) << 30) |
           (uint64_t)(feature & 0x3FFFFFFF);
}

// The feature bits naming piece `piece_a` of body A and `piece_b` of the other side (0 for the static world), to be
// or-ed into a key (they sit above the 20 bits of the shape feature).
static inline uint64_t PieceBits(int piece_a, int piece_b)
{
    return ((uint64_t)(piece_a & 31) << 25) | ((uint64_t)(piece_b & 31) << 20);
}

// The smallest power of two >= value (at least `minimum`), and its log2.
static inline int NextPow2(int value, int minimum, int *out_log2)
{
    int log2 = 0;
    while ((1 << log2) < minimum)
    {
        log2++;
    }
    while ((1 << log2) < value && log2 < 30)
    {
        log2++;
    }
    *out_log2 = log2;
    return 1 << log2;
}

// Release a plain heap array of `capacity` elements (safe when NULL): the warm table and the per-body scratch arrays,
// which are a hash table and three arrays sized together rather than lists (the lists are LArrays).
static inline void FreeArray(void **items, int capacity, size_t element_bytes)
{
    if (*items)
    {
        Deallocate(items, (size_t)capacity * element_bytes);
    }
}

// Whether body `i` takes part in the solve this step: dynamic (has mass) and awake.
static inline bool IsAwakeDynamic(const World3d *w, int i)
{
    return i >= 0 && BODIES(w)[i].inv_mass > 0.0f && !BODIES(w)[i].asleep;
}

// Whether body `i` is asleep.
static inline bool IsAsleep(const World3d *w, int i)
{
    return i >= 0 && BODIES(w)[i].asleep;
}

// What a step's detection needs to know about the world around the bodies.
typedef struct StaticWorld
{
    const Space2d *space;
    float origin_x; // World-local corner of the grid
    float origin_y;
    float restitution;
    float friction;
    MatterGrid *volume; // The world's volume (World3d_Volume), or NULL before it is made
} StaticWorld;

//----------------------------------------------------------------------------------
// Convex polyhedra (boxes, hulls, blocks, convex pieces), shared by detection and ray casting
//----------------------------------------------------------------------------------

#define POLY_MAX_POINTS BODY3D_MAX_HULL_POINTS
#define POLY_MAX_VERTS (2 * POLY_MAX_POINTS) // A prism's 2n; a convex piece has at most BODY3D_MAX_CONVEX_POINTS (24)
#define POLY_MAX_FACES BODY3D_MAX_CONVEX_FACES // A convex piece's at most 44 (a prism's n + 2 is fewer)
#define POLY_MAX_EDGES BODY3D_MAX_CONVEX_EDGES // A convex piece's at most 66 (a prism's 3n is fewer)
#define POLY_MAX_FACE_VERTS BODY3D_MAX_CONVEX_POINTS // Corners of one face (a prism's cap has n <= 16)
#define POLY_MAX_FACE_INDICES (2 * BODY3D_MAX_CONVEX_EDGES) // All faces' corner loops (a prism's 6n is fewer)
#define CLIP_MAX_POINTS (2 * POLY_MAX_VERTS)
_Static_assert(BODY3D_MAX_CONVEX_POINTS <= POLY_MAX_VERTS, "a convex piece's corners must fit a polyhedron");
_Static_assert(POLY_MAX_EDGES < 128, "an edge contact's key holds each edge index in 7 bits");
_Static_assert(POLY_MAX_VERTS <= 32, "a clipped point's id holds an incident corner in 5 bits");

typedef struct Polyhedron
{
    Vector3d centre;
    int vertex_count;
    Vector3d vertex[POLY_MAX_VERTS];
    int face_count;
    Vector3d face_normal[POLY_MAX_FACES]; // Outward unit normals
    float face_offset[POLY_MAX_FACES];    // dot(normal, p) on the face
    bool face_open[POLY_MAX_FACES];       // May be the contact face (false: a block face against another block)
    int face_first[POLY_MAX_FACES + 1];   // Face f's corners are face_index[face_first[f] .. face_first[f + 1])
    int face_index[POLY_MAX_FACE_INDICES]; // Counter-clockwise seen from outside
    int edge_count;
    int edge_v0[POLY_MAX_EDGES];
    int edge_v1[POLY_MAX_EDGES];
    Vector3d edge_dir[POLY_MAX_EDGES];    // Unit
    int edge_group[POLY_MAX_EDGES];       // Its direction group
    int group_count;
    int group_rep[POLY_MAX_EDGES];        // A group's first edge (its direction is the group's)
} Polyhedron;

// The polyhedron of a placed box, hull or convex piece (world3d_collide.c).
void PolyhedronOfPose(const Body3dPiecePose *pose, Polyhedron *out);
// The matter cells a body collides by, or NULL for any other body (world3d_collide.c).
MatterGrid *CellsOf(const Body3d *body);

//----------------------------------------------------------------------------------
// Collision detection in world3d_collide.c, called by the broad phase and the step (world3d.c)
//----------------------------------------------------------------------------------

// A body's reach for the broad phase and the pair and plane tests: its bounding radius, widened for a matter body to
// its cells' box.
float BodyReach(const Body3d *body);
// Body `index` against the static world (the floor, border walls and blocks), appending its contacts.
void CollideStatic(World3d *w, const StaticWorld *world, int index);
// A hash of what the static world contributes to `body`'s static contacts (the grid's corner and size, and the block
// cells under it), to tell whether last step's contacts still hold.
uint64_t StaticWorldKey(const StaticWorld *world, const Body3d *body);
// Bodies a and b (a < b) against each other, when their bounding spheres meet, appending their contacts.
void CollidePair(World3d *w, int a, int b);
// Whether piece `p` of `body` is the hull matter derived from its cells (`has_cells`: the body is matter, see CellsOf). Such
// a piece stands for the cells in the broad phase, shadows and ray casts; a body collides and is hit by its cells instead.
bool IsDerivedHull(const Body3d *body, int p, bool has_cells);
// A matter body touches by its cell boxes, so a pair or a floor can find a contact at every touching box corner.
// ReduceContacts cuts the contacts from `first` to the end of this step's list down to `limit`, the deepest and then the
// most spread (CollidePair does it for a pair's cell contacts, CollideStatic for a body against the static world).
#define MATTER_CONTACT_LIMIT 4
void ReduceContacts(World3d *w, int first, int limit);

//----------------------------------------------------------------------------------
// Seams between static bodies in world3d_seams.c, found by the step (world3d.c) and read by detection
//----------------------------------------------------------------------------------

// Bring the static pieces' closed faces up to date when the static layout has changed, and fold each static body's
// closed faces into its shape key (so call it after this step's shape keys are taken).
void World3dSeams_Update(World3d *w);
// The closed faces of piece `piece` of body `body` (bit f: face f of its polyhedron, PolyhedronOfPose), 0 when none.
uint64_t World3dSeams_ClosedFaces(const World3d *w, int body, int piece);
// Release the seams' storage (World3d_Destroy).
void World3dSeams_Free(World3d *w);

//----------------------------------------------------------------------------------
// The per-step contact handling in world3d_solver.c, called in order by Step (world3d.c)
//----------------------------------------------------------------------------------

// Wake sleepers that lost support, are embedded, or are touched by an awake body.
void WakeSleepers(World3d *w);
// The begin and end touch events of this step.
void UpdateTouches(World3d *w);
// Put the solved contacts first and set active_count.
void PartitionActiveContacts(World3d *w);
// Arms, tangents, effective masses, materials, bounce targets and the warm start.
void PrepareContacts(World3d *w, const StaticWorld *world);
// The sequential-impulse velocity iterations.
void VelocityIterations(World3d *w);
// The NGS position iterations.
void PositionIterations(World3d *w);
// Rebuild the warm table from this step's contacts.
void StoreWarm(World3d *w);
// After World3d_DetachBody's swap-pop took body `removed` out and moved body `moved_from` into its slot (-1: it was the
// last body, nothing moved): renumber last step's contacts, warm impulses and touches so the next step carries on as if
// nothing else changed (no begin or end events for the other bodies' touches), and wake the bodies that touched it.
void RenumberAfterRemoval(World3d *w, int removed, int moved_from);
// Sleep timers and islands.
void SleepIslands(World3d *w, float dt);

#endif // WORLD3D_INTERNAL_H
