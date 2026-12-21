#include <math.h>
#include "entities/sun.h"

// atan2(-0.8321, -0.5547): the direction of the fixed sun the walls were first shaded with (up and to the left).
#define SUN_DEFAULT_HEADING (-2.1588f)
#define SUN_DEFAULT_STRENGTH 0.45f
#define SUN_DEFAULT_AMBIENT 0.55f
// 50 degrees: a new sun starts high enough to light the roofs well yet low enough for visible shadows. (Data saved before
// elevation existed means SCENE_SUN_OVERHEAD instead; the scene migration applies that itself.)
#define SUN_DEFAULT_ELEVATION 0.8727f

// The values a new sun starts with: the shading the fixed sun used before lights were entities, 50 degrees up.
SunComponentParams SunComponent_DefaultParams(void)
{
    return (SunComponentParams){.heading = SUN_DEFAULT_HEADING,
                                .elevation = SUN_DEFAULT_ELEVATION,
                                .strength = SUN_DEFAULT_STRENGTH,
                                .ambient = SUN_DEFAULT_AMBIENT};
}

// True when a brightness level is finite and inside 0 .. 1.
static bool IsUnitLevel(float value)
{
    return isfinite(value) && value >= 0.0f && value <= 1.0f;
}

// True when every value is in range (shared by Initialise and IsValid, so the two can never disagree).
static bool SunValuesValid(float heading, float elevation, float strength, float ambient)
{
    return isfinite(heading) && isfinite(elevation) && elevation >= 0.0f && elevation <= LIGHT_ELEVATION_MAX &&
           IsUnitLevel(strength) && IsUnitLevel(ambient);
}

// Initialise a sun from params. Returns false when a value is out of range (see the header).
bool SunComponent_Initialise(SunComponent *component, const SunComponentParams *params)
{
    if (!component || !params || !SunValuesValid(params->heading, params->elevation, params->strength, params->ambient))
    {
        return false;
    }
    *component = (SunComponent){.heading = params->heading,
                                .elevation = params->elevation,
                                .strength = params->strength,
                                .ambient = params->ambient};
    return true;
}

// Return whether the component holds values SunComponent_Initialise would accept.
bool SunComponent_IsValid(const SunComponent *component)
{
    return component &&
           SunValuesValid(component->heading, component->elevation, component->strength, component->ambient);
}

// Build the render lighting from a sun.
SceneLight SceneLight_FromSun(const SunComponent *component)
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
