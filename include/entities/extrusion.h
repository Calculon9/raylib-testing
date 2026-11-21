#ifndef EXTRUSION_COMPONENT_H
#define EXTRUSION_COMPONENT_H
#include <stdbool.h>

// Gives a polygon entity a visual HEIGHT, so a tilted perspective camera draws it as a solid (walls and a
// raised roof) instead of a flat shape. Purely visual: the collider and everything else stay the flat footprint
// polygon. Under a flat top-down camera the entity draws exactly as it always did.
typedef struct ExtrusionComponent
{
    float height; // Height of the walls in WORLD units (> 0, finite).
} ExtrusionComponent;

typedef struct ExtrusionComponentParams
{
    float height;
} ExtrusionComponentParams;

// Initialise an extrusion from params. Returns false when the height is not finite and positive.
bool ExtrusionComponent_Initialise(ExtrusionComponent *component, const ExtrusionComponentParams *params);

// Return whether the component holds a finite, positive height.
bool ExtrusionComponent_IsValid(const ExtrusionComponent *component);

#endif
