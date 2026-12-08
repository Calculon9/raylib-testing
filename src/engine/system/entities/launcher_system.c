#include "system/entities/launcher_system.h"
#include "entities/entity_registry.h"
#include "world/world.h"
#include "world/world3d.h" // A 3D world's bodies

// Tick one entity's launcher cooldown (when it has one) by delta_time seconds, clamping at zero.
static void TickLauncherCooldown(EntityId id, float delta_time)
{
    LauncherComponent *launcher = EntityRegistry_GetLauncher(id);
    if (!launcher || launcher->cooldown_remaining <= 0.0f)
    {
        return;
    }
    launcher->cooldown_remaining -= delta_time;
    if (launcher->cooldown_remaining < 0.0f)
    {
        launcher->cooldown_remaining = 0.0f;
    }
}

// Tick the cooldown_remaining of every launcher in a world by delta_time seconds, clamping at zero.
// Mirrors PortalSystem_Update: walk the world's objects and look each one up in the registry.
void LauncherSystem_Update(World2d *world, float delta_time)
{
    if (!world || delta_time <= 0.0f)
    {
        return;
    }
    const Newtonoid2d *objects = (const Newtonoid2d *)world->objects.items;
    for (int object_index = 0; object_index < world->objects.count; object_index++)
    {
        TickLauncherCooldown(objects[object_index].id, delta_time);
    }
}

void LauncherSystem_UpdateWorld3d(World2d *world, float delta_time)
{
    if (!world || !world->world3d || delta_time <= 0.0f)
    {
        return;
    }
    for (int i = 0; i < World3d_BodyCount(world->world3d); i++)
    {
        TickLauncherCooldown(World3d_Bodies(world->world3d)[i].id, delta_time);
    }
}
