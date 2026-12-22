#include <math.h>
#include <string.h>
#include "entities/light.h"

// A point light's starting values: a warm lamp glow a few units across.
#define LIGHT_DEFAULT_COLOUR ((ColourRgba){255, 200, 112, 255})
#define LIGHT_DEFAULT_RADIUS 6.0f
#define LIGHT_DEFAULT_INTENSITY 1.0f
#define LIGHT_DEFAULT_FALLOFF 0.5f // A new light is half way to the soft curve (a saved light without the key loads as 0)

// Light anchor names, indexed by LightAnchor.
static const char *const s_light_anchor_names[LIGHT_ANCHOR_COUNT] = {"base", "middle", "top"};
const char *LightAnchor_ToName(int anchor)
{
    return (anchor >= 0 && anchor < LIGHT_ANCHOR_COUNT) ? s_light_anchor_names[anchor] : NULL;
}

bool LightAnchor_FromName(const char *name, int *out_anchor)
{
    for (int i = 0; name && out_anchor && i < LIGHT_ANCHOR_COUNT; i++)
    {
        if (!strcmp(name, s_light_anchor_names[i]))
        {
            *out_anchor = i;
            return true;
        }
    }
    return false;
}

// The values a new point light starts with: a warm lamp glow a few units across, on the ground under its entity.
LightComponentParams LightComponent_DefaultParams(void)
{
    return (LightComponentParams){
        .colour = LIGHT_DEFAULT_COLOUR,
        .radius = LIGHT_DEFAULT_RADIUS,
        .intensity = LIGHT_DEFAULT_INTENSITY,
        .anchor = LIGHT_ANCHOR_BASE, // On the ground under the entity, as lights were before they had a height
        .height_offset = 0.0f,
        .falloff = LIGHT_DEFAULT_FALLOFF};
}

// True when every value is in range (shared by Initialise and IsValid, so the two can never disagree).
static bool LightValuesValid(float radius, float intensity, int anchor, float height_offset, float falloff)
{
    return isfinite(radius) && radius > 0.0f && radius <= LIGHT_RADIUS_MAX && isfinite(intensity) && intensity >= 0.0f &&
           intensity <= LIGHT_INTENSITY_MAX && anchor >= 0 && anchor < LIGHT_ANCHOR_COUNT && isfinite(height_offset) &&
           fabsf(height_offset) <= LIGHT_HEIGHT_OFFSET_MAX && isfinite(falloff) && falloff >= 0.0f &&
           falloff <= LIGHT_FALLOFF_MAX;
}
// Initialise a light from params. Returns false when a value is out of range (see the header).
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params)
{
    if (!component || !params ||
        !LightValuesValid(params->radius, params->intensity, params->anchor, params->height_offset, params->falloff))
    {
        return false;
    }
    *component = (LightComponent){.colour = params->colour,
                                  .radius = params->radius,
                                  .intensity = params->intensity,
                                  .anchor = params->anchor,
                                  .height_offset = params->height_offset,
                                  .falloff = params->falloff};
    return true;
}

// Return whether the component holds values LightComponent_Initialise would accept.
bool LightComponent_IsValid(const LightComponent *component)
{
    return component &&
           LightValuesValid(component->radius, component->intensity, component->anchor, component->height_offset,
                            component->falloff);
}
// The lighting of a world with no Sun anywhere above it: none. Ambient 1 and strength 0 give every wall a shade of
// exactly 1, so walls draw in the plain fill colour like the roof. (The sun's own defaults live in
// SunComponent_DefaultParams, used when a Sun is added.)
SceneLight SceneLight_Unlit(void)
{
    return (SceneLight){.toward_sun = {0.0f, 0.0f},
                        .strength = 0.0f,
                        .ambient = 1.0f,
                        .sun_elevation = SCENE_SUN_OVERHEAD, // Roofs at full brightness
                        .ambient_red = 1.0f, // Fully lit until Lighting_ResolveForWorld applies an AMBIENCE
                        .ambient_green = 1.0f,
                        .ambient_blue = 1.0f};
}

// `light` without the point light carried by `entity_id` (the rest keep their order).
SceneLight SceneLight_WithoutPointLight(const SceneLight *light, EntityId entity_id)
{
    SceneLight result = *light;
    result.point_count = 0;
    for (int i = 0; i < light->point_count; i++)
    {
        if (light->points[i].entity_id != entity_id)
        {
            result.points[result.point_count++] = light->points[i];
        }
    }
    return result;
}
