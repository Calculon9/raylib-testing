#ifndef LIGHT_COMPONENT_H
#define LIGHT_COMPONENT_H
#include <stdbool.h>
#include "math/cvectors.h" // Vector2d
#include "colour/colour.h" // ColourRgba

// What kind of light an entity carries.
typedef enum LightType
{
    LIGHT_TYPE_SUN = 0, // Directional: shades the extruded walls of its world (heading, strength, ambient)
    LIGHT_TYPE_POINT,   // A pool of coloured light around the entity (colour, radius, intensity) in the light map
                        // (UniverseRenderer_DrawLighting), which also shades and rim-lights the walls of its world
    LIGHT_TYPE_COUNT
} LightType;

// Limits of a point light.
#define LIGHT_RADIUS_MAX 200.0f  // World units
#define LIGHT_INTENSITY_MAX 4.0f // 1 = the light's colour at the centre; above 1 brighter (each channel saturates)

// A light. A SUN lights the extruded buildings of its world, and of every world nested inside it that has no sun of its
// own (see Lighting_ResolveForWorld). A POINT light adds a pool of light around its entity in the light map. Attached to
// a world itself (see EntityComponent_AppliesTo), a light is that world's global light: a SUN whatever its type. It is
// purely visual: an entity that carries one should take no part in physics (sun_0 and lamp_0 have no roles, no
// collision mask and are static).
typedef struct LightComponent
{
    int type;          // LightType
    float heading;     // SUN: direction TOWARD the sun in world space, radians counter-clockwise from +x.
    float strength;    // SUN: extra brightness (0 .. 1) of a wall that faces the sun squarely.
    float ambient;     // SUN: brightness (0 .. 1) of a wall that faces directly away from the sun.
    ColourRgba colour; // POINT: colour of the light
    float radius;      // POINT: reach in world units of its world (> 0, at most LIGHT_RADIUS_MAX)
    float intensity;   // POINT: brightness at the centre (0 .. LIGHT_INTENSITY_MAX)
} LightComponent;

typedef struct LightComponentParams
{
    int type;
    float heading;
    float strength;
    float ambient;
    ColourRgba colour;
    float radius;
    float intensity;
} LightComponentParams;

// The settings-file / scene name of a light type ("sun", "point"), or NULL when out of range; and the reverse (false for
// an unknown name).
const char *LightType_ToName(int type);
bool LightType_FromName(const char *name, int *out_type);

// The values a new light starts with: the shading the fixed sun used before lights were entities.
LightComponentParams LightComponent_DefaultParams(void);

// Initialise a light from params. Returns false when the type is unknown, a value is not finite, strength / ambient is
// outside 0 .. 1, the radius is not in (0, LIGHT_RADIUS_MAX] or the intensity not in [0, LIGHT_INTENSITY_MAX].
bool LightComponent_Initialise(LightComponent *component, const LightComponentParams *params);

// Return whether the component holds values LightComponent_Initialise would accept.
bool LightComponent_IsValid(const LightComponent *component);

// Point lights that shade one world's walls in a frame (more in the same world are ignored by the wall shading; the
// light map still draws them).
#define SCENE_MAX_POINT_LIGHTS 8

// A point light as the wall shading (the lit-solid shader, gfx2d.h) uses it: where it is in its world and how much light
// of each colour it gives at its centre (colour 0 .. 1 times intensity, so up to LIGHT_INTENSITY_MAX). The shader's
// arrays hold SCENE_MAX_POINT_LIGHTS; change both together.
typedef struct ScenePointLight
{
    Vector2d position; // World-local position of the light's entity
    float radius;      // Reach in world units
    float red;
    float green;
    float blue;
} ScenePointLight;

// The lighting a draw actually uses: a unit vector toward the sun plus the two brightness levels, and the point lights
// of the world. Resolved once per world per frame (Lighting_ResolveForWorld) and handed to the renderer, which never
// touches components.
typedef struct SceneLight
{
    Vector2d toward_sun; // Unit vector, world space
    float strength;
    float ambient;
    int shade_bands; // Cel shading: 0 = smooth, else the face shade snaps to this many tones (the cel shading effect)
    // The world's ambient light per channel (its AMBIENCE, or the nearest ancestor's: colour x (1 - darkness), 0 .. 1;
    // 1 with none). Walls are kept out of the light map, so their shading applies the darkness itself.
    float ambient_red;
    float ambient_green;
    float ambient_blue;
    int point_count; // Point lights in `points` (lights in the same world as the walls)
    ScenePointLight points[SCENE_MAX_POINT_LIGHTS];
} SceneLight;

// The lighting of a world with no light entity anywhere above it: NONE. Ambient is 1 and strength 0, so every wall keeps the
// plain fill colour (the same as the roof) and the scene shows no lighting effects at all.
SceneLight SceneLight_Unlit(void);

// Build the render lighting from a component.
SceneLight SceneLight_FromComponent(const LightComponent *component);

#endif
