#include "system/entities/projectile_system.h"
#include "entities/entity_registry.h"
#include "system/entities/damage_system.h"
#include "world/world.h"

// Tick the lifetime_remaining of every projectile in a world by delta_time seconds and consume those that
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