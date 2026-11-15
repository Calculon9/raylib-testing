/**********************************************************************************************
 *
 * DAMAGE SYSTEM MODULE
 *
 **********************************************************************************************/
#include "system/entities/damage_system.h"
#include "combat/projectile.h"
#include "entities/entity_registry.h"
#include "entities/health.h"
#include "world/world.h"
#include "world/world_internal.h"

// Pure rule: may `source` hurt `target`? See the header for the rules.
bool DamageRules_CanHit(const Newtonoid2d *source, const Newtonoid2d *target)
{
    if (!source || !target || !IsProjectile(source))
    {
        return false;
    }

    // A source without a ProjectileComponent has no owner, so it may hit anything.
    const ProjectileComponent *projectile = EntityRegistry_GetProjectile(source->id);
    EntityId owner_id = projectile ? projectile->owner_id : INVALID_ENTITY_ID;
    return owner_id != target->id ||
           (source->capabilities & ENTITY_CAPABILITY_AFFECT_OWNER) != 0;
}

// Remove `amount` health from a damageable target and schedule its deletion when defeated.
bool DamageSystem_ApplyAmount(World2d *world, Newtonoid2d *target, float amount)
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
void DamageSystem_ConsumeSource(World2d *world, Newtonoid2d *source)
{
    if (!world || !source || !(source->status_flags & ENTITY_STATUS_FLAG_ALIVE))
    {
        return;
    }

    source->status_flags &= ~ENTITY_STATUS_FLAG_ALIVE;
    ScheduleEntityDeletion(&world->scheduled_world_cmds, source->id, 0, 0, 1, 1);
}

// Resolve one hit: damage the target, then consume the source whether or not it was damageable.
bool DamageSystem_ResolveHit(World2d *world, Newtonoid2d *source, Newtonoid2d *target)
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
bool DamageSystem_ResolveEnvironmentHit(World2d *world, Newtonoid2d *entity)
{
    if (!world || !IsProjectile(entity))
    {
        return false;
    }

    DamageSystem_ConsumeSource(world, entity);
    return true;
}

// Classify a detected pair and queue a HitEvent for each direction the rules allow.
DamageHitResult DamageSystem_QueuePair(World2d *world, const Newtonoid2d *first, const Newtonoid2d *second)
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
        Newtonoid2d *source = GetEntityByID(world, event->source_id);
        Newtonoid2d *target = GetEntityByID(world, event->target_id);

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