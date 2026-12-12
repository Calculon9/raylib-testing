#include "system/entities/projectile_system.h"
#include "entities/entity_registry.h"
#include "system/entities/damage_system.h"
#include "world/world.h"
#include "world/world3d.h" // A 3D world's shots

// Consume every projectile that landed (an arcing shot reaching the ground), then tick the lifetime_remaining of every projectile in a world by delta_time seconds and consume those that
// reach zero. Mirrors LauncherSystem_Update: walk the world's objects and look each one up in the
// registry. The component is keyed by EntityId, so a projectile moved between worlds (portal teleport)
// keeps its remaining lifetime and is ticked by the world that now holds it, once per frame.
// Expiry reuses DamageSystem_ConsumeSource (clears ALIVE and schedules deletion with no delay), the same
// rule as a spent hit. That only enqueues a command, so the object array is not modified while walking it.
void ProjectileSystem_Update(World2d *world, float delta_time)
{
    if (!world || delta_time <= 0.0f)
    {
        return;
    }

    Newtonoid2d *objects = (Newtonoid2d *)world->objects.items;
    for (int object_index = 0; object_index < world->objects.count; object_index++)
    {
        ProjectileComponent *projectile = EntityRegistry_GetProjectile(objects[object_index].id);

        // An arcing shot that reached the ground (z = 0) is spent, exactly like one that hit something. ConsumeSource
        // ignores a projectile that is no longer alive, so a hit and a landing in the same step consume it once.
        if (projectile && (objects[object_index].status_flags & ENTITY_STATUS_FLAG_LANDED))
        {
            projectile->lifetime_remaining = 0.0f;
            DamageSystem_ConsumeSource(world, &objects[object_index]);
            continue;
        }
        // A remaining lifetime of 0 means "never expires" (a component attached from COMP) or "already consumed".
        if (!projectile || projectile->lifetime_remaining <= 0.0f)
        {
            continue;
        }

        projectile->lifetime_remaining -= delta_time;
        if (projectile->lifetime_remaining <= 0.0f)
        {
            projectile->lifetime_remaining = 0.0f; // Stays 0 so the consumed projectile is not processed again
            DamageSystem_ConsumeSource(world, &objects[object_index]);
        }
    }
}

void ProjectileSystem_UpdateWorld3d(World2d *world, float delta_time)
{
    if (!world || !world->world3d || delta_time <= 0.0f)
    {
        return;
    }
    // The expired shots are gathered first: removing a body renumbers the others.
    EntityId expired[64];
    int expired_count = 0;
    for (int i = 0; i < World3d_BodyCount(world->world3d); i++)
    {
        EntityId id = World3d_Bodies(world->world3d)[i].id;
        ProjectileComponent *projectile = EntityRegistry_GetProjectile(id);
        if (!projectile || projectile->lifetime_remaining <= 0.0f)
        {
            continue; // Not a shot, or one that never expires
        }
        projectile->lifetime_remaining -= delta_time;
        if (projectile->lifetime_remaining <= 0.0f && expired_count < 64)
        {
            projectile->lifetime_remaining = 0.0f;
            expired[expired_count++] = id;
        }
    }
    for (int i = 0; i < expired_count; i++)
    {
        LOG_INFO("3D shot %d expired (its lifetime ran out).\n", expired[i]);
        World3d_RemoveBody(expired[i]);
    }
}
