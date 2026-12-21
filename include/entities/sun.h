#ifndef SUN_COMPONENT_H
#define SUN_COMPONENT_H
#include <stdbool.h>
#include "entities/light.h" // SceneLight, LIGHT_ELEVATION_MAX

// A world's sun: the directional light that shades the extruded walls of its world, and of every world nested inside it
// that has no sun of its own (see Lighting_ResolveForWorld). A WORLD component (see EntityComponent_AppliesTo): it is
// attached to a world's id, never to a plain entity, and a world holds at most one. A world without one is lit by its
// nearest ancestor's; with none anywhere above it the world is unlit. It is the same kind of per-world setting as an
// AmbienceComponent.
typedef struct SunComponent
{
    float heading;   // Direction TOWARD the sun in world space, radians counter-clockwise from +x (any finite angle).
    float elevation; // Height of the sun above the horizon, radians, 0 .. LIGHT_ELEVATION_MAX (3D view only).
    float strength;  // Extra brightness (0 .. 1) of a wall that faces the sun squarely.
    float ambient;   // Brightness (0 .. 1) of a wall that faces directly away from the sun.
} SunComponent;

typedef struct SunComponentParams
{
    float heading;
    float elevation;
    float strength;
    float ambient;
} SunComponentParams;

// The values a new sun starts with: the shading the fixed sun used before lights were entities, 50 degrees up.
SunComponentParams SunComponent_DefaultParams(void);

// Initialise a sun from params. Returns false when a value is not finite, strength / ambient is outside 0 .. 1 or the
// elevation is outside 0 .. LIGHT_ELEVATION_MAX.
bool SunComponent_Initialise(SunComponent *component, const SunComponentParams *params);

// Return whether the component holds values SunComponent_Initialise would accept.
bool SunComponent_IsValid(const SunComponent *component);

// Build the render lighting from a sun (no point lights; the ambience is applied later by Lighting_ResolveForWorld).
SceneLight SceneLight_FromSun(const SunComponent *component);

#endif
