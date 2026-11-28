#ifndef LIGHT_COMPONENT_H
#define LIGHT_COMPONENT_H
#include <stdbool.h>
#include "math/cvectors.h" // Vector2d

// A directional light (the sun). An entity carrying one lights the extruded buildings of its world, and of every world
// nested inside it that has no light of its own (see Lighting_ResolveForWorld). It is purely visual: the entity that
// carries it should take no part in physics (the sun_0 prefab has no roles, no collision mask and is static).
typedef struct LightComponent
{
    float heading;  // Direction TOWARD the sun in world space, radians counter-clockwise from +x.
    float strength; // Extra brightness (0 .. 1) of a wall that faces the sun squarely.
    float ambient;  // Brightness (0 .. 1) of a wall that faces directly away from the sun.
} LightComponent;

typedef struct LightComponentParams
{
    float heading;
    float strength;
    float ambient;
} LightComponentParams;

// The values a new light starts with: the shading the fixed sun used before lights were entities.
LightComponentParams LightComponent_DefaultParams(void);

// Initialise a light from params. Returns false when a value is not finite or strength / ambient is outside 0 .. 1.
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params);

// Return whether the component holds finite values with strength and ambient in 0 .. 1.
bool LightComponent_IsValid(const LightComponent *component);

// The lighting a draw actually uses: a unit vector toward the sun plus the two brightness levels. Resolved once per world
// per frame (Lighting_ResolveForWorld) and handed to the renderer, which never touches components.
typedef struct SceneLight
{
    Vector2d toward_sun; // Unit vector, world space
    float strength;
    float ambient;
    int shade_bands; // Cel shading: 0 = smooth, else the face shade snaps to this many tones (the cel shading effect)
} SceneLight;

// The lighting of a world with no light entity anywhere above it: NONE. Ambient is 1 and strength 0, so every wall keeps the
// plain fill colour (the same as the roof) and the scene shows no lighting effects at all.
SceneLight SceneLight_Unlit(void);

// Build the render lighting from a component.
SceneLight SceneLight_FromComponent(const LightComponent *component);

#endif
