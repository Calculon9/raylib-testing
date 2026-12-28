/**********************************************************************************************
*
PLAYER TARGET MODULE
*
The body play mode possesses, of either kind. Play mode (player_system.c) owns the mouse look, the camera and the keys;
this module hides whether the body is a 3D body (world3d.h) or a 2D entity (body2d.h): it finds the body, says whether
it can move, gives its head (where a first-person camera sits) and reach, and drives it (a walking velocity and a facing).
*
**********************************************************************************************/
#ifndef PLAYER_TARGET_H
#define PLAYER_TARGET_H
#include <stdbool.h>
#include "entities/entity_id.h" // EntityId
#include "math/cvectors3d.h"    // Vector3d
#include "world/world.h"        // World
struct World3d;
struct Body3d;
struct Body2d;
// A played body, resolved afresh each frame (the pointers are valid until a body is added to or removed from its world).
typedef struct PlayerTarget
{
    World *world;            // The body's world (either kind)
    struct World3d *world3d; // The same world when it is a 3D world (the 3D-only camera ray casts), else NULL
    struct Body3d *body3d;   // The body when it is a 3D body, else NULL
    struct Body2d *body2d;   // The body when it is a 2D entity, else NULL
    Vector3d base;           // The body's reference point in the world's local space (a 3D body's centre, a 2D entity's anchor at its z)
    float top;               // How far the body's top is above 'base' (a 3D body's local top, a 2D entity's extrusion height)
    float min_eye;           // The least height the eye sits above 'base' (a flat 2D entity still sees from above its base)
    float reach;             // The body's bounding radius (world units)
} PlayerTarget;
// The id of the selection's primary entity when it is a body of either kind, else INVALID_ENTITY_ID.
EntityId PlayerTarget_Selected(void);
// Resolve body `id` (a 3D body or a 2D entity). False when it is neither, or its world cannot be found.
bool PlayerTarget_Find(EntityId id, PlayerTarget *out);
// Where the eye sits, in the world's local space: 'base' raised by eye_share of the body's top (at least min_eye).
Vector3d PlayerTarget_Head(const PlayerTarget *target, float eye_share);
// Whether the body can move: not static, not pinned (no inverse mass).
bool PlayerTarget_CanMove(const PlayerTarget *target);
// One frame of driving: ease the body's level velocity toward `wish_velocity` (world-local, z ignored) by `blend` (0 to 1),
// waking it when it is asked to move, and turn it upright to face `forward_local` (a level unit direction; zero keeps its
// facing). Its vertical motion is left to gravity, and it is kept from spinning.
void PlayerTarget_Drive(const PlayerTarget *target, Vector3d wish_velocity, Vector3d forward_local, float blend);
#endif // PLAYER_TARGET_H