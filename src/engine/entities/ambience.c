#include <math.h>
#include "entities/ambience.h"

#define AMBIENCE_DEFAULT_DARKNESS 0.5f

// The values a new ambience starts with: half dark, neutral colour.
AmbienceComponentParams AmbienceComponent_DefaultParams(void)
{
    return (AmbienceComponentParams){.darkness = AMBIENCE_DEFAULT_DARKNESS, .colour = {255, 255, 255, 255}};
}

// True when darkness is a finite value in 0 .. 1 (shared by Initialise and IsValid so they cannot disagree).
static bool DarknessValid(float darkness)
{
    return isfinite(darkness) && darkness >= 0.0f && darkness <= 1.0f;
}

// Initialise an ambience from params. Returns false when darkness is not finite or outside 0 .. 1.
bool AmbienceComponent_Initialise(AmbienceComponent *component, const AmbienceComponentParams *params)
{
    if (!component || !params || !DarknessValid(params->darkness))
    {
        return false;
    }
    *component = (AmbienceComponent){.darkness = params->darkness, .colour = params->colour};
    return true;
}

// Return whether the component holds values AmbienceComponent_Initialise would accept.
bool AmbienceComponent_IsValid(const AmbienceComponent *component)
{
    return component && DarknessValid(component->darkness);
}

// The light-map brightness the ambience leaves: its colour times (1 - darkness), fully opaque.
ColourRgba AmbienceComponent_AmbientLight(const AmbienceComponent *component)
{
    float level = 1.0f - component->darkness;
    return (ColourRgba){(unsigned char)((float)component->colour.r * level + 0.5f),
                        (unsigned char)((float)component->colour.g * level + 0.5f),
                        (unsigned char)((float)component->colour.b * level + 0.5f), 255};
}
