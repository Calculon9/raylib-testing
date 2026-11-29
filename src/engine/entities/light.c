#include <math.h>
#include <string.h>
#include "entities/light.h"

// atan2(-0.8321, -0.5547): the direction of the fixed sun the walls were first shaded with (up and to the left).
#define LIGHT_DEFAULT_HEADING (-2.1588f)
#define LIGHT_DEFAULT_STRENGTH 0.45f
#define LIGHT_DEFAULT_AMBIENT 0.55f
// A point light's starting values: a warm lamp glow a few units across.
#define LIGHT_DEFAULT_COLOUR ((ColourRgba){255, 200, 112, 255})
#define LIGHT_DEFAULT_RADIUS 6.0f
#define LIGHT_DEFAULT_INTENSITY 1.0f

// Light type names, indexed by LightType.
static const char *const s_light_type_names[LIGHT_TYPE_COUNT] = {"sun", "point"};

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
        .colour = LIGHT_DEFAULT_COLOUR,
        .radius = LIGHT_DEFAULT_RADIUS,
        .intensity = LIGHT_DEFAULT_INTENSITY};
}

// True when a brightness level is finite and inside 0 .. 1.
static bool IsUnitLevel(float value)
{
    return isfinite(value) && value >= 0.0f && value <= 1.0f;
}

// True when every value is in range (shared by Initialise and IsValid, so the two can never disagree).
static bool LightValuesValid(int type, float heading, float strength, float ambient, float radius, float intensity)
{
    return type >= 0 && type < LIGHT_TYPE_COUNT && isfinite(heading) && IsUnitLevel(strength) && IsUnitLevel(ambient) &&
           isfinite(radius) && radius > 0.0f && radius <= LIGHT_RADIUS_MAX && isfinite(intensity) &&
           intensity >= 0.0f && intensity <= LIGHT_INTENSITY_MAX;
}

// Initialise a light from params. Returns false when a value is out of range (see the header).
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params)
{
    if (!component || !params ||
        !LightValuesValid(params->type, params->heading, params->strength, params->ambient, params->radius,
                          params->intensity))
    {
        return false;
    }
    *component = (LightComponent){.type = params->type,
                                  .heading = params->heading,
                                  .strength = params->strength,
                                  .ambient = params->ambient,
                                  .colour = params->colour,
                                  .radius = params->radius,
                                  .intensity = params->intensity};
    return true;
}

// Return whether the component holds values LightComponent_Initialise would accept.
bool LightComponent_IsValid(const LightComponent *component)
{
    return component && LightValuesValid(component->type, component->heading, component->strength, component->ambient,
                                         component->radius, component->intensity);
}

// The lighting of a world with no light entity anywhere above it: none. Ambient 1 and strength 0 give every wall a shade of
// exactly 1, so walls draw in the plain fill colour like the roof. (The sun's own defaults live in
// LightComponent_DefaultParams, used when a light is added.)
SceneLight SceneLight_Unlit(void)
{
    return (SceneLight){.toward_sun = {0.0f, 0.0f},
                        .strength = 0.0f,
                        .ambient = 1.0f,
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
        .ambient_red = 1.0f, // Fully lit until Lighting_ResolveForWorld applies an AMBIENCE
        .ambient_green = 1.0f,
        .ambient_blue = 1.0f};
}
