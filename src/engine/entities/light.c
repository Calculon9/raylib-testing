#include <math.h>
#include "entities/light.h"

// atan2(-0.8321, -0.5547): the direction of the fixed sun the walls were first shaded with (up and to the left).
#define LIGHT_DEFAULT_HEADING (-2.1588f)
#define LIGHT_DEFAULT_STRENGTH 0.45f
#define LIGHT_DEFAULT_AMBIENT 0.55f

// The values a new light starts with: the shading the fixed sun used before lights were entities.
LightComponentParams LightComponent_DefaultParams(void)
{
    return (LightComponentParams){
        .heading = LIGHT_DEFAULT_HEADING,
        .strength = LIGHT_DEFAULT_STRENGTH,
        .ambient = LIGHT_DEFAULT_AMBIENT};
}

// True when a brightness level is finite and inside 0 .. 1.
static bool IsUnitLevel(float value)
{
    return isfinite(value) && value >= 0.0f && value <= 1.0f;
}

// Initialise a light from params. Returns false when a value is not finite or strength / ambient is outside 0 .. 1.
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params)
{
    if (!component || !params || !isfinite(params->heading) || !IsUnitLevel(params->strength) ||
        !IsUnitLevel(params->ambient))
    {
        return false;
    }
    *component = (LightComponent){.heading = params->heading, .strength = params->strength, .ambient = params->ambient};
    return true;
}

// Return whether the component holds finite values with strength and ambient in 0 .. 1.
bool LightComponent_IsValid(const LightComponent *component)
{
    return component && isfinite(component->heading) && IsUnitLevel(component->strength) &&
           IsUnitLevel(component->ambient);
}

// The lighting of a world with no light entity anywhere above it: none. Ambient 1 and strength 0 give every wall a shade of
// exactly 1, so walls draw in the plain fill colour like the roof. (The sun's own defaults live in
// LightComponent_DefaultParams, used when a light is added.)
SceneLight SceneLight_Unlit(void)
{
    return (SceneLight){.toward_sun = {0.0f, 0.0f}, .strength = 0.0f, .ambient = 1.0f};
}

// Build the render lighting from a component.
SceneLight SceneLight_FromComponent(const LightComponent *component)
{
    return (SceneLight){
        .toward_sun = {cosf(component->heading), sinf(component->heading)},
        .strength = component->strength,
        .ambient = component->ambient};
}
