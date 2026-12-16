#include <math.h>
#include <string.h>
#include "entities/light.h"

// atan2(-0.8321, -0.5547): the direction of the fixed sun the walls were first shaded with (up and to the left).
#define LIGHT_DEFAULT_HEADING (-2.1588f)
#define LIGHT_DEFAULT_STRENGTH 0.45f
#define LIGHT_DEFAULT_AMBIENT 0.55f
// 50 degrees: a new sun starts high enough to light the roofs well yet low enough for visible shadows. (Data saved before
// elevation existed means SCENE_SUN_OVERHEAD instead; the loaders apply that themselves.)
#define LIGHT_DEFAULT_ELEVATION 0.8727f
// A point light's starting values: a warm lamp glow a few units across.
#define LIGHT_DEFAULT_COLOUR ((ColourRgba){255, 200, 112, 255})
#define LIGHT_DEFAULT_RADIUS 6.0f
#define LIGHT_DEFAULT_INTENSITY 1.0f

// Light type and anchor names, indexed by LightType / LightAnchor.
static const char *const s_light_type_names[LIGHT_TYPE_COUNT] = {"sun", "point"};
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

const char *LightType_ToName(int type)
{
    return (type >= 0 && type < LIGHT_TYPE_COUNT) ? s_light_type_names[type] : NULL;
}

bool LightType_FromName(const char *name, int *out_type)
{
    for (int i = 0; name && out_type && i < LIGHT_TYPE_COUNT; i++)
    {
        if (!strcmp(name, s_light_type_names[i]))
        {
            *out_type = i;
            return true;
        }
    }
    return false;
}

// The values a new light starts with: the shading the fixed sun used before lights were entities.
LightComponentParams LightComponent_DefaultParams(void)
{
    return (LightComponentParams){
        .type = LIGHT_TYPE_SUN,
        .heading = LIGHT_DEFAULT_HEADING,
        .strength = LIGHT_DEFAULT_STRENGTH,
        .ambient = LIGHT_DEFAULT_AMBIENT,
        .elevation = LIGHT_DEFAULT_ELEVATION,
        .colour = LIGHT_DEFAULT_COLOUR,
        .radius = LIGHT_DEFAULT_RADIUS,
        .intensity = LIGHT_DEFAULT_INTENSITY,
        .anchor = LIGHT_ANCHOR_BASE, // On the ground under the entity, as lights were before they had a height
        .height_offset = 0.0f};
}

// True when a brightness level is finite and inside 0 .. 1.
static bool IsUnitLevel(float value)
{
    return isfinite(value) && value >= 0.0f && value <= 1.0f;
}

// True when every value is in range (shared by Initialise and IsValid, so the two can never disagree).
static bool LightValuesValid(int type, float heading, float strength, float ambient, float elevation, float radius,
                             float intensity, int anchor, float height_offset)
{
    return type >= 0 && type < LIGHT_TYPE_COUNT && isfinite(heading) && IsUnitLevel(strength) && IsUnitLevel(ambient) &&
           isfinite(elevation) && elevation >= 0.0f && elevation <= LIGHT_ELEVATION_MAX && isfinite(radius) && radius > 0.0f && radius <= LIGHT_RADIUS_MAX && isfinite(intensity) &&
           intensity >= 0.0f && intensity <= LIGHT_INTENSITY_MAX && anchor >= 0 && anchor < LIGHT_ANCHOR_COUNT &&
           isfinite(height_offset) && fabsf(height_offset) <= LIGHT_HEIGHT_OFFSET_MAX;
}

// Initialise a light from params. Returns false when a value is out of range (see the header).
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params)
{
    if (!component || !params ||
        !LightValuesValid(params->type, params->heading, params->strength, params->ambient, params->elevation,
                          params->radius, params->intensity, params->anchor, params->height_offset))
    {
        return false;
    }
    *component = (LightComponent){.type = params->type,
                                  .heading = params->heading,
                                  .strength = params->strength,
                                  .ambient = params->ambient,
                                  .elevation = params->elevation,
                                  .colour = params->colour,
                                  .radius = params->radius,
                                  .intensity = params->intensity,
                                  .anchor = params->anchor,
                                  .height_offset = params->height_offset};
    return true;
}

// Return whether the component holds values LightComponent_Initialise would accept.
bool LightComponent_IsValid(const LightComponent *component)
{
    return component && LightValuesValid(component->type, component->heading, component->strength, component->ambient,
                                         component->elevation, component->radius, component->intensity, component->anchor,
                                         component->height_offset);
}

// The lighting of a world with no light entity anywhere above it: none. Ambient 1 and strength 0 give every wall a shade of
// exactly 1, so walls draw in the plain fill colour like the roof. (The sun's own defaults live in
// LightComponent_DefaultParams, used when a light is added.)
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

// Build the render lighting from a component.
SceneLight SceneLight_FromComponent(const LightComponent *component)
{
    return (SceneLight){
        .toward_sun = {cosf(component->heading), sinf(component->heading)},
        .strength = component->strength,
        .ambient = component->ambient,
        .sun_elevation = component->elevation,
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
