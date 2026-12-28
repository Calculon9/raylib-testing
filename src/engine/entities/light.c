#include <math.h>
#include <string.h>
#include "entities/light.h"

// A point light's starting values: a warm lamp glow a few units across.
#define LIGHT_DEFAULT_COLOUR ((ColourRgba){255, 200, 112, 255})
#define LIGHT_DEFAULT_RADIUS 6.0f
#define LIGHT_DEFAULT_INTENSITY 1.0f
#define LIGHT_DEFAULT_CONE_SOFTNESS 0.3f // A spot light's edge fades over the outer 30% of its angle until set otherwise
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
        .falloff = LIGHT_DEFAULT_FALLOFF,
        .cone_angle = 0.0f, // A point light until a cone is set
        .cone_softness = LIGHT_DEFAULT_CONE_SOFTNESS,
        .heading = 0.0f,
        .pitch = -LIGHT_PITCH_MAX}; // Straight down
}

// True when every value is in range (shared by Initialise and IsValid, so the two can never disagree).
static bool LightValuesValid(const LightComponent *light)
{
    return isfinite(light->radius) && light->radius > 0.0f && light->radius <= LIGHT_RADIUS_MAX &&
           isfinite(light->intensity) && light->intensity >= 0.0f && light->intensity <= LIGHT_INTENSITY_MAX &&
           light->anchor >= 0 && light->anchor < LIGHT_ANCHOR_COUNT && isfinite(light->height_offset) &&
           fabsf(light->height_offset) <= LIGHT_HEIGHT_OFFSET_MAX && isfinite(light->falloff) && light->falloff >= 0.0f &&
           light->falloff <= LIGHT_FALLOFF_MAX && isfinite(light->cone_angle) && light->cone_angle >= 0.0f &&
           light->cone_angle <= LIGHT_CONE_ANGLE_MAX && isfinite(light->cone_softness) && light->cone_softness >= 0.0f &&
           light->cone_softness <= LIGHT_CONE_SOFTNESS_MAX && isfinite(light->heading) && isfinite(light->pitch) &&
           fabsf(light->pitch) <= LIGHT_PITCH_MAX;
}
// Initialise a light from params. Returns false when a value is out of range (see the header).
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params)
{
    if (!component || !params)
    {
        return false;
    }
    const LightComponent candidate = {.colour = params->colour,
                                      .radius = params->radius,
                                      .intensity = params->intensity,
                                      .anchor = params->anchor,
                                      .height_offset = params->height_offset,
                                      .falloff = params->falloff,
                                      .cone_angle = params->cone_angle,
                                      .cone_softness = params->cone_softness,
                                      .heading = params->heading,
                                      .pitch = params->pitch};
    if (!LightValuesValid(&candidate))
    {
        return false;
    }
    *component = candidate;
    return true;
}

// Return whether the component holds values LightComponent_Initialise would accept.
bool LightComponent_IsValid(const LightComponent *component)
{
    return component && LightValuesValid(component);
}
bool LightComponent_IsSpot(const LightComponent *light)
{
    return light && light->cone_angle > 0.0f;
}
Vector3d LightComponent_LocalDirection(const LightComponent *light)
{
    const float flat = cosf(light->pitch);
    return (Vector3d){flat * cosf(light->heading), flat * sinf(light->heading), sinf(light->pitch)};
}
void LightCone_Cosines(const LightComponent *light, float *out_cos_outer, float *out_cos_inner)
{
    // The fade takes `softness` of the half-angle, from the outer edge in: the inner edge is that much narrower.
    *out_cos_outer = cosf(light->cone_angle);
    *out_cos_inner = cosf(light->cone_angle * (1.0f - light->cone_softness));
}
float LightCone_Factor(float cos_outer, float cos_inner, float cos_angle)
{
    if (cos_angle <= cos_outer)
    {
        return 0.0f;
    }
    if (cos_angle >= cos_inner)
    {
        return 1.0f;
    }
    // A hard edge (inner = outer) never reaches here; otherwise smoothstep between the two edges.
    const float t = (cos_angle - cos_outer) / (cos_inner - cos_outer);
    return t * t * (3.0f - (2.0f * t));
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
