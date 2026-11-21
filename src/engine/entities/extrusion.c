#include <math.h>
#include "entities/extrusion.h"

// Initialise an extrusion from params. Returns false when the height is not finite and positive.
bool ExtrusionComponent_Initialise(ExtrusionComponent *component, const ExtrusionComponentParams *params)
{
    if (!component || !params || !isfinite(params->height) || params->height <= 0.0f)
    {
        return false;
    }
    *component = (ExtrusionComponent){.height = params->height};
    return true;
}

// Return whether the component holds a finite, positive height.
bool ExtrusionComponent_IsValid(const ExtrusionComponent *component)
{
    return component && isfinite(component->height) && component->height > 0.0f;
}
