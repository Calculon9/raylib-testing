#include "world/lighting.h"
#include "entities/entity_flags.h"
#include "entities/entity_registry.h"
#include "physics/newtonoid.h"

// Room for the lights a scene is expected to hold (one per world, a handful of worlds). A scene with more lights than
// this still works: the first MAX_LIGHT_CANDIDATES are considered.
#define MAX_LIGHT_CANDIDATES 32

EntityId Lighting_FindLightEntity(const Universe *universe, const World2d *world)
{
    if (!universe)
    {
        return INVALID_ENTITY_ID;
    }

    EntityId light_entities[MAX_LIGHT_CANDIDATES];
    int light_count = EntityRegistry_GetLightEntities(light_entities, MAX_LIGHT_CANDIDATES);
    if (light_count > MAX_LIGHT_CANDIDATES)
    {
        light_count = MAX_LIGHT_CANDIDATES;
    }
    if (light_count <= 0)
    {
        return INVALID_ENTITY_ID;
    }

    // Walk from the world up through its ancestors to the root (the hop cap turns a corrupt chain into "not found").
    EntityId world_id = world ? world->grid_space.object.id : Universe_GetRootWorldId(universe);
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH + 1 && world_id != INVALID_ENTITY_ID; hops++)
    {
        for (int i = 0; i < light_count; i++)
        {
            if (EntityRegistry_GetEntityWorldId(light_entities[i]) != world_id)
            {
                continue;
            }
            const Newtonoid2d *entity = EntityRegistry_GetEntity(light_entities[i]);
            const LightComponent *light = EntityRegistry_GetLight(light_entities[i]);
            // A LIGHT carried by the world itself is the world's global light: a sun whatever its type. Otherwise only a
            // live SUN entity shades the walls; point lights work through the light map (UniverseRenderer_DrawLighting).
            bool world_light = light_entities[i] == world_id;
            bool sun_entity = entity && (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) && light &&
                              light->type == LIGHT_TYPE_SUN;
            if (light && (world_light || sun_entity))
            {
                return light_entities[i];
            }
        }
        world_id = Universe_GetWorldParentId(universe, world_id); // INVALID above the root, which ends the walk
    }
    return INVALID_ENTITY_ID;
}

SceneLight Lighting_ResolveForWorld(const Universe *universe, const World2d *world)
{
    EntityId light_entity = Lighting_FindLightEntity(universe, world);
    const LightComponent *light = (light_entity != INVALID_ENTITY_ID) ? EntityRegistry_GetLight(light_entity) : NULL;
    return light ? SceneLight_FromComponent(light) : SceneLight_Unlit();
}
