/**********************************************************************************************
 *
 * DAMAGE SYSTEM MODULE
 *
 * Owns the rules for damage dealers (entities with a DamageComponent) hurting damageable
 * entities (entities with a HealthComponent). Only projectiles deal damage today.
 *
 **********************************************************************************************/
#ifndef DAMAGE_SYSTEM_H
#define DAMAGE_SYSTEM_H

#include <stdbool.h>
#include "physics/newtonoid.h"

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;

// Outcome of a damage-relevant pair, reported to the contact detector.
typedef enum DamageHitResult
{
    DAMAGE_HIT_NONE = 0,  // Neither body is a damage dealer: the pair is a plain contact.
    DAMAGE_HIT_IGNORED,   // A dealer overlapped a body it may not hurt (its owner): no contact at all.
    DAMAGE_HIT_QUEUED     // At least one hit was queued: the contact is still emitted for the solver.
} DamageHitResult;

// One detected hit, queued by contact detection and applied by DamageSystem_Update. Ids (not
// pointers) are stored because the object array can grow before the queue is drained.
typedef struct HitEvent
{
    EntityId source_id; // The damage dealer.
    EntityId target_id; // The body it touched.
} HitEvent;

// Pure rule: may `source` hurt `target`? A source must be a projectile. A projectile never hits
// its owner unless it has ENTITY_CAPABILITY_AFFECT_OWNER; every other target is hit (friendly fire on).
bool DamageRules_CanHit(const Newtonoid2d *source, const Newtonoid2d *target);

// The parts of the rules that need only ids, shared by the 2D and the 3D engines. OwnerAllows: a dealer `source_id`
// may hurt `target_id` unless the target is the owner named by its ProjectileComponent (none: no owner) and
// `affects_owner` is false. ApplyToHealth: take `amount` from the target's HealthComponent (when it has health left);
// true when that defeated it (health reached 0).
bool DamageRules_OwnerAllows(EntityId source_id, EntityId target_id, bool affects_owner);
bool DamageRules_ApplyToHealth(EntityId target_id, float amount);

// The 3D engine's hits (call after World3d_Update): every touch that began this frame between bodies, or between a
// body and a wall or block, through the shared rules. A dealer is a body with a ProjectileComponent; it hurts the
// body it touches by its DamageComponent amount (none: 0) unless that is its owner, a defeated body (health 0) is
// removed, and the dealer is consumed (removed), as a 2D projectile is. A dealer touching a wall or block is consumed;
// the floor does not consume it (it is the ground a lobbed shot lands on, as in 2D).
void DamageSystem_UpdateWorld3d(World3d *world);

// Remove `amount` health from a damageable target. A defeated target is scheduled for deletion
// (delay 0, so it is removed at the start of the next update). Returns true when it was defeated.
bool DamageSystem_ApplyAmount(World2d *world, Newtonoid2d *target, float amount);

// Clear a dealer's ALIVE flag and schedule its removal once collision processing completes.
void DamageSystem_ConsumeSource(World2d *world, Newtonoid2d *source);

// Resolve one hit: damage the target by the source's DamageComponent amount, then consume the
// source (even when the target was not damageable). Returns false when the rules reject the hit.
bool DamageSystem_ResolveHit(World2d *world, Newtonoid2d *source, Newtonoid2d *target);

// A damage dealer that touches a container wall or a solid cell is consumed (it no longer bounces
// until expiry). Called by the wall and solid-cell detectors in place of emitting the contact.
// Returns true when entity was a projectile and has been consumed; false leaves it to the solver.
bool DamageSystem_ResolveEnvironmentHit(World2d *world, Newtonoid2d *entity);

// Classify a detected pair and queue a HitEvent for each direction the rules allow. Applies nothing:
// DamageSystem_Update does that. Returns what the detector should do with the pair's contact.
DamageHitResult DamageSystem_QueuePair(World2d *world, const Newtonoid2d *first, const Newtonoid2d *second);

// Apply and clear the queued hits. Runs after World2d_ResolveSleepWakes (so late-detected pairs are queued)
// and immediately before World2d_SolveContacts. Events whose source was already consumed are skipped.
void DamageSystem_Update(World2d *world);

#endif
