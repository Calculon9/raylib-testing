#include "system/entities/launcher_system.h"
#include "entities/entity_registry.h"
#include "world/world.h"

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
        LauncherComponent *launcher = EntityRegistry_GetLauncher(objects[object_index].id);
        if (!launcher || launcher->cooldown_remaining <= 0.0f)
        {
            continue;
        }

        launcher->cooldown_remaining -= delta_time;
        if (launcher->cooldown_remaining < 0.0f)
        {
            launcher->cooldown_remaining = 0.0f;
        }
    }
}
