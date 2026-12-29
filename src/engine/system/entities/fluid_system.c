#include "system/entities/fluid_system.h"
#include "entities/entity_registry.h"
#include "entities/fluid_catalogue.h"
#include "world/world3d.h"

void FluidSystem_UpdateWorld3d(World3d *world)
{
    if (!world)
    {
        return;
    }
    Body3d *bodies = World3d_Bodies(world);
    for (int i = 0; i < World3d_BodyCount(world); i++)
    {
        Body3d *body = &bodies[i];
        const FluidComponent *fluid = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetFluid(body->id) : NULL;
        const FluidType *type = fluid ? FluidCatalogue_Get(fluid->fluid_type) : NULL;
        const float mass = type ? FluidComponent_LiquidMass(fluid, type->density) : 0.0f;
        if (body->contents_mass != mass)
        {
            Body3d_SetContentsMass(body, mass);
        }
    }
}
