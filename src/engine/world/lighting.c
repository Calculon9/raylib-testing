#include "world/lighting.h"
#include "entities/entity_flags.h"
#include "entities/entity_registry.h"
#include "entities/ambience.h" // AmbienceComponent_AmbientLight
#include <math.h>              // fmaxf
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

bool Lighting_IsLivePointLight(EntityId light_id, const LightComponent **out_light, const Newtonoid2d **out_entity)
{
    const LightComponent *light = EntityRegistry_GetLight(light_id);
    const Newtonoid2d *entity = EntityRegistry_GetEntity(light_id);
    bool live = light && light->type == LIGHT_TYPE_POINT && light->intensity > 0.0f && entity &&
                (entity->status_flags & ENTITY_STATUS_FLAG_ALIVE) &&
                !EntityRegistry_HasComponent(light_id, ENTITY_COMPONENT_WORLD);
    if (out_light)
    {
        *out_light = light;
    }
    if (out_entity)
    {
        *out_entity = entity;
    }
    return live;
}

float Lighting_PointLightHeight(const LightComponent *light, const Newtonoid2d *entity)
{
    if (!light || !entity)
    {
        return 0.0f;
    }
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    float extruded = extrusion ? extrusion->height : 0.0f;
    float anchor = (light->anchor == LIGHT_ANCHOR_TOP) ? extruded
                                                       : (light->anchor == LIGHT_ANCHOR_MIDDLE ? 0.5f * extruded : 0.0f);
    return fmaxf(0.0f, entity->z + anchor + light->height_offset);
}

// Add the live point lights that sit in `world_id` to `scene` (up to SCENE_MAX_POINT_LIGHTS), for the wall shading. A
// light in another world is in other coordinates, so it does not shade these walls.
static void CollectWorldPointLights(EntityId world_id, SceneLight *scene)
{
    EntityId light_entities[MAX_LIGHT_CANDIDATES];
    int light_count = EntityRegistry_GetLightEntities(light_entities, MAX_LIGHT_CANDIDATES);
    light_count = light_count > MAX_LIGHT_CANDIDATES ? MAX_LIGHT_CANDIDATES : light_count;
    scene->point_count = 0;
    for (int i = 0; i < light_count && scene->point_count < SCENE_MAX_POINT_LIGHTS; i++)
    {
        const LightComponent *light = NULL;
        const Newtonoid2d *entity = NULL;
        if (EntityRegistry_GetEntityWorldId(light_entities[i]) != world_id ||
            !Lighting_IsLivePointLight(light_entities[i], &light, &entity))
        {
            continue;
        }
        // Colour from 0 .. 255 to 0 .. 1, times the intensity, once here rather than per face.
        float scale = light->intensity / 255.0f;
        scene->points[scene->point_count++] = (ScenePointLight){.position = entity->anchor_position,
                                                                .height = Lighting_PointLightHeight(light, entity),
                                                                .radius = light->radius,
                                                                .red = (float)light->colour.r * scale,
                                                                .green = (float)light->colour.g * scale,
                                                                .blue = (float)light->colour.b * scale,
                                                                .entity_id = light_entities[i]};
    }
}

SceneLight Lighting_ResolveForWorld(const Universe *universe, const World2d *world)
{
    EntityId light_entity = Lighting_FindLightEntity(universe, world);
    const LightComponent *light = (light_entity != INVALID_ENTITY_ID) ? EntityRegistry_GetLight(light_entity) : NULL;
    SceneLight scene = light ? SceneLight_FromComponent(light) : SceneLight_Unlit();
    if (!universe)
    {
        return scene;
    }
    EntityId world_id = world ? world->grid_space.object.id : Universe_GetRootWorldId(universe);
    CollectWorldPointLights(world_id, &scene);

    // The ambient light: the world's own AMBIENCE, else the nearest ancestor's (as the light map lays them down), else
    // none (fully lit). The hop cap turns a corrupt chain into "none".
    for (int hops = 0; hops <= UNIVERSE_MAX_WORLD_DEPTH + 1 && world_id != INVALID_ENTITY_ID; hops++)
    {
        const AmbienceComponent *ambience = EntityRegistry_GetAmbience(world_id);
        if (ambience)
        {
            ColourRgba ambient = AmbienceComponent_AmbientLight(ambience);
            scene.ambient_red = (float)ambient.r / 255.0f;
            scene.ambient_green = (float)ambient.g / 255.0f;
            scene.ambient_blue = (float)ambient.b / 255.0f;
            break;
        }
        world_id = Universe_GetWorldParentId(universe, world_id);
    }
    return scene;
}
