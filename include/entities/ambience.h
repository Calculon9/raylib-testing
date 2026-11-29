#ifndef AMBIENCE_COMPONENT_H
#define AMBIENCE_COMPONENT_H
#include <stdbool.h>
#include "colour/colour.h" // ColourRgba

// A world's ambient light: how dark the world is away from point lights, and the colour of the light that is left.
// A WORLD component (see EntityComponent_AppliesTo): it is attached to a world's id, never to a plain entity. A world
// without one shows its parent world's ambience; the root world's sets the scene's base (none = fully lit). See
// UniverseRenderer_DrawLighting.
typedef struct AmbienceComponent
{
    float darkness;    // 0 (fully lit) .. 1 (black away from point lights)
    ColourRgba colour; // Colour of the ambient light that is left (white = neutral)
} AmbienceComponent;

typedef struct AmbienceComponentParams
{
    float darkness;
    ColourRgba colour;
} AmbienceComponentParams;

// The values a new ambience starts with: half dark, neutral colour.
AmbienceComponentParams AmbienceComponent_DefaultParams(void);

// Initialise an ambience from params. Returns false when darkness is not finite or outside 0 .. 1.
bool AmbienceComponent_Initialise(AmbienceComponent *component, const AmbienceComponentParams *params);

// Return whether the component holds values AmbienceComponent_Initialise would accept.
bool AmbienceComponent_IsValid(const AmbienceComponent *component);

// The light-map brightness the ambience leaves: its colour times (1 - darkness), fully opaque.
ColourRgba AmbienceComponent_AmbientLight(const AmbienceComponent *component);

#endif
