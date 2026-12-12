#include "system/entities/mesh_animation_system.h"
#include "entities/entity_registry.h"
#include "world/world.h"
#include "world/world3d.h" // A 3D world's bodies

void MeshAnimationSystem_UpdateWorld3d(World2d *world, float delta_time)
{
    if (!world || !world->world3d || delta_time <= 0.0f)
    {
        return;
    }
    // Each body's mesh (when it has one) by its id, as the launcher system walks a world's bodies.
    for (int i = 0; i < World3d_BodyCount(world->world3d); i++)
    {
        MeshComponent_Advance(EntityRegistry_GetMesh(World3d_Bodies(world->world3d)[i].id), delta_time);
    }
}
