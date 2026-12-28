/**********************************************************************************************
 *
 * DAMAGE SYSTEM MODULE
 *
 **********************************************************************************************/
#include "system/entities/damage_system.h"
#include "combat/projectile.h"
#include "entities/entity_registry.h"
#include "world/world2d.h"
#include "entities/health.h"
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/world3d.h" // 3D worlds' touch events and bodies

bool DamageRules_OwnerAllows(EntityId source_id, EntityId target_id, bool affects_owner)
{
    // A source without a ProjectileComponent has no owner, so it may hit anything.
    const ProjectileComponent *projectile = EntityRegistry_GetProjectile(source_id);
    EntityId owner_id = projectile ? projectile->owner_id : INVALID_ENTITY_ID;
    return owner_id != target_id || affects_owner;
}

bool DamageRules_ApplyToHealth(EntityId target_id, float amount)
{
    HealthComponent *health = EntityRegistry_GetHealth(target_id);
    return HealthComponent_IsValid(health) && health->current_health > 0.0f && HealthComponent_ApplyDamage(health, amount);
}

// Pure rule: may `source` hurt `target`? See the header for the rules.
bool DamageRules_CanHit(const Body2d *source, const Body2d *target)
{
    if (!source || !target || !IsProjectile(source))
    {
        return false;
    }
    return DamageRules_OwnerAllows(source->id, target->id, (source->capabilities & ENTITY_CAPABILITY_AFFECT_OWNER) != 0);
}

// One 3D body's id of an event side (INVALID_ENTITY_ID for the static world or an index out of range).
static EntityId BodyIdOf(const World3d *w, int index)
{
    return (index >= 0 && index < World3d_BodyCount(w)) ? World3d_Bodies(w)[index].id : INVALID_ENTITY_ID;
}

// Add `id` to the list of bodies to remove (once).
static void MarkForRemoval(EntityId *list, int *count, int capacity, EntityId id)
{
    for (int i = 0; i < *count; i++)
    {
        if (list[i] == id)
        {
            return;
        }
    }
    if (*count < capacity)
    {
        list[(*count)++] = id;
    }
}

// One 3D hit: `source` (a dealer: it has a ProjectileComponent) touched `target`. With the 2D rules: the owner is
// spared, the target loses the dealer's DamageComponent amount (defeated: removed), and the dealer is consumed unless
// its template persists.
static void Resolve3dHit(EntityId source, EntityId target, EntityId *removals, int *removal_count, int capacity)
{
    // The shot's AFFECT_OWNER capability lets it hit its own shooter, as a 2D shot's does (DamageRules_CanHit).
    const Body3d *source_body = World3d_GetBody(source, NULL);
    const bool affect_owner = source_body && (source_body->flags.capabilities & ENTITY_CAPABILITY_AFFECT_OWNER);
    if (!EntityRegistry_GetProjectile(source) || !DamageRules_OwnerAllows(source, target, affect_owner))
    {
        return;
    }
    // Only a DAMAGEABLE, ALIVE target loses health (IsDamageable's rule for a 2D body); the shot is spent either way.
    const Body3d *target_body = World3d_GetBody(target, NULL);
    const bool damageable = target_body && (target_body->flags.capabilities & ENTITY_CAPABILITY_DAMAGEABLE) &&
                            (target_body->flags.status_flags & ENTITY_STATUS_FLAG_ALIVE);
    const DamageComponent *damage = EntityRegistry_GetDamage(source);
    if (damageable && DamageRules_ApplyToHealth(target, damage ? damage->amount : 0.0f))
    {
        MarkForRemoval(removals, removal_count, capacity, target);
    }
    // A spent shot is consumed by the touch; a persisting one (a catapult's ball) carries on.
    if (!Projectile_PersistsOnImpact(source))
    {
        MarkForRemoval(removals, removal_count, capacity, source);
    }
}

void DamageSystem_UpdateWorld3d(World3d *world)
{
    World3d *w = world;
    int event_count = 0;
    const World3dEvent *events = World3d_Events(w, &event_count);
    if (!w || event_count == 0)
    {
        return;
    }
    // Removals wait until every event is read: removing a body renumbers the others.
    EntityId removals[64];
    int removal_count = 0;
    for (int i = 0; i < event_count; i++)
    {
        const World3dEvent *e = &events[i];
        if (!e->begin)
        {
            continue;
        }
        EntityId body = BodyIdOf(w, e->body);
        if (e->kind == WORLD3D_TOUCH_BODY)
        {
            // Both ways: two dealers can each hit the other.
            EntityId other = BodyIdOf(w, e->other);
            Resolve3dHit(body, other, removals, &removal_count, 64);
            Resolve3dHit(other, body, removals, &removal_count, 64);
        }
        else if (EntityRegistry_GetProjectile(body) && !Projectile_PersistsOnImpact(body))
        {
            // A spent shot that touches a wall or a block is consumed (DamageSystem_ResolveEnvironmentHit's rule), and
            // one that lands on the floor is spent as a landed 2D shot is (ProjectileSystem_Update). A persisting shot
            // (a catapult's ball) stays through all of it.
            LOG_INFO("3D shot %d consumed: it touched %s.\n", body,
                     (e->kind == WORLD3D_TOUCH_FLOOR) ? "the floor" : "a wall or block");
            MarkForRemoval(removals, &removal_count, 64, body);
        }
    }
    for (int i = 0; i < removal_count; i++)
    {
        World3d_RemoveBody(removals[i]);
    }
}

// Remove `amount` health from a damageable target and schedule its deletion when defeated.
bool DamageSystem_ApplyAmount(World2d *world, Body2d *target, float amount)
{
    // ApplyEntityDamage checks IsDamageable itself and clears ALIVE on defeat.
    if (!world || !ApplyEntityDamage(target, amount))
    {
        return false;
    }

    ScheduleEntityDeletion(&world->scheduled_world_cmds, target->id, 0, 0, 1, 1);
    return true;
}

// Mark a dealer inactive and schedule safe removal after collision processing completes.
void DamageSystem_ConsumeSource(World2d *world, Body2d *source)
{
    if (!world || !source || !(source->status_flags & ENTITY_STATUS_FLAG_ALIVE))
    {
        return;
    }

    source->status_flags &= ~ENTITY_STATUS_FLAG_ALIVE;
    ScheduleEntityDeletion(&world->scheduled_world_cmds, source->id, 0, 0, 1, 1);
}

// Resolve one hit: damage the target, then consume the source whether or not it was damageable.
bool DamageSystem_ResolveHit(World2d *world, Body2d *source, Body2d *target)
{
    if (!world || !DamageRules_CanHit(source, target))
    {
        return false;
    }

    // A dealer without a DamageComponent deals nothing but is still consumed.
    const DamageComponent *damage = EntityRegistry_GetDamage(source->id);
    DamageSystem_ApplyAmount(world, target, damage ? damage->amount : 0.0f);
    DamageSystem_ConsumeSource(world, source);
    return true;
}

// Consume a projectile that touched a container wall or solid cell. Non-projectiles are untouched.
// Clearing ALIVE here also stops the entity emitting any further contact this frame: the pair,
// wall and solid-cell detectors all reject entities that are no longer ALIVE.
bool DamageSystem_ResolveEnvironmentHit(World2d *world, Body2d *entity)
{
    if (!world || !IsProjectile(entity))
    {
        return false;
    }

    DamageSystem_ConsumeSource(world, entity);
    return true;
}

// Classify a detected pair and queue a HitEvent for each direction the rules allow.
DamageHitResult DamageSystem_QueuePair(World2d *world, const Body2d *first, const Body2d *second)
{
    if (!world || !first || !second || (!IsProjectile(first) && !IsProjectile(second)))
    {
        return DAMAGE_HIT_NONE;
    }

    // Test both directions (no short circuit): two projectiles can each hit the other.
    bool queued = false;
    if (DamageRules_CanHit(first, second))
    {
        HitEvent event = {.source_id = first->id, .target_id = second->id};
        queued = LArray_Push(&world->hit_events, &event) || queued;
    }
    if (DamageRules_CanHit(second, first))
    {
        HitEvent event = {.source_id = second->id, .target_id = first->id};
        queued = LArray_Push(&world->hit_events, &event) || queued;
    }
    return queued ? DAMAGE_HIT_QUEUED : DAMAGE_HIT_IGNORED;
}

// Apply and clear the queued hits, in the order contact detection found them.
void DamageSystem_Update(World2d *world)
{
    if (!world)
    {
        return;
    }

    for (int i = 0; i < world->hit_events.count; i++)
    {
        const HitEvent *event = (const HitEvent *)LArray_Get(&world->hit_events, i);
        Body2d *source = World2d_GetBody(world, event->source_id);
        Body2d *target = World2d_GetBody(world, event->target_id);

        // A source consumed by an earlier event this frame must not hit a second target. The target
        // is re-validated inside ApplyEntityDamage (damageable, alive, health left).
        if (!source || !target || !(source->status_flags & ENTITY_STATUS_FLAG_ALIVE))
        {
            continue;
        }
        DamageSystem_ResolveHit(world, source, target);
    }

    LArray_Reset(&world->hit_events);
}