#ifndef LIGHT_COMPONENT_H
#define LIGHT_COMPONENT_H
#include <stdbool.h>
#include "math/cvectors2d.h" // Vector2d
#include "math/cvectors3d.h" // Vector3d (a spot light's direction)
#include "colour/colour.h" // ColourRgba
#include "entities/entity_id.h" // EntityId (the entity carrying a point light)

// A sun's height above the horizon (SunComponent) runs from 0 (on the horizon) to LIGHT_ELEVATION_MAX (overhead).
// SCENE_SUN_OVERHEAD is the flat sun of the 2D view and of every scene saved before elevation existed (it reproduces
// their 3D shading).
#define LIGHT_ELEVATION_MAX 1.57079633f // pi / 2, radians
#define SCENE_SUN_OVERHEAD LIGHT_ELEVATION_MAX

// Limits of a point light.
#define LIGHT_RADIUS_MAX 200.0f  // World units
#define LIGHT_INTENSITY_MAX 4.0f // 1 = the light's colour at the centre; above 1 brighter (each channel saturates)
#define LIGHT_HEIGHT_OFFSET_MAX 200.0f // World units, either way from the anchor
// Falloff runs from 0 (the light fades in a straight line from its centre to zero at its radius, how every light
// looked before falloff existed) to LIGHT_FALLOFF_MAX (a soft curve: a rounded bright core that eases to zero at the
// radius with no visible edge). Values between blend the two.
#define LIGHT_FALLOFF_MAX 1.0f

// Limits of a spot light's cone (see LightComponent). The widest cone is a hemisphere.
#define LIGHT_CONE_ANGLE_MAX 1.57079633f // pi / 2, radians (half-angle)
#define LIGHT_CONE_SOFTNESS_MAX 1.0f
#define LIGHT_PITCH_MAX 1.57079633f // pi / 2, radians
// Where on its entity a point light sits, before its height offset: the light's height is the entity's height off the
// ground (z) plus the anchor's height up the entity's extrusion (none without one) plus the offset.
typedef enum LightAnchor
{
    LIGHT_ANCHOR_BASE = 0, // The bottom of the entity (a lamp on the ground, a glowing projectile's base)
    LIGHT_ANCHOR_MIDDLE,   // Half way up its extrusion (an orb)
    LIGHT_ANCHOR_TOP,      // The top of its extrusion (a lamp post: follows the post's height)
    LIGHT_ANCHOR_COUNT
} LightAnchor;

// A point light: a pool of coloured light around its entity in the light map (UniverseRenderer_DrawLighting), which also
// shades and rim-lights the walls of its world. It is carried by an entity or a 3D body, never by a world (a world's
// directional light is its SunComponent, see sun.h). It is purely visual: an entity that carries one should take no part
// in physics (2d_lamp has no roles, no collision mask and is static).
typedef struct LightComponent
{
    ColourRgba colour;   // Colour of the light
    float radius;        // Reach in world units of its world (> 0, at most LIGHT_RADIUS_MAX)
    float intensity;     // Brightness at the centre (0 .. LIGHT_INTENSITY_MAX)
    int anchor;          // LightAnchor, where on the entity the light sits
    float height_offset; // World units up (or down) from the anchor (|offset| <= LIGHT_HEIGHT_OFFSET_MAX)
    float falloff;       // 0 .. LIGHT_FALLOFF_MAX: 0 linear fade (the original look), 1 soft curve (see Lighting_FalloffReach)
    // A SPOT light shines only inside a cone. cone_angle 0 is a point light (shines all round, as every light did before
    // cones). The cone points along (heading, pitch) in the entity's own axes (it turns with the entity): heading about
    // z from its forward x axis, pitch above the horizontal (negative points down, the default). Full brightness lies
    // inside the inner part of the cone and fades to nothing at cone_angle; cone_softness is the share of the angle the
    // fade takes (0 a hard edge, 1 a fade from the axis). The cone only shapes the light: its reach, falloff and shadows
    // are the point light's.
    float cone_angle;    // Half-angle in radians, 0 (a point light) .. LIGHT_CONE_ANGLE_MAX
    float cone_softness; // 0 .. LIGHT_CONE_SOFTNESS_MAX
    float heading;       // Radians about z from the entity's forward axis (any angle)
    float pitch;         // Radians above the horizontal, -LIGHT_PITCH_MAX .. LIGHT_PITCH_MAX (negative points down)
} LightComponent;

typedef struct LightComponentParams
{
    ColourRgba colour;
    float radius;
    float intensity;
    int anchor;
    float height_offset;
    float falloff;
    float cone_angle;    // 0 = a point light
    float cone_softness;
    float heading;
    float pitch;
} LightComponentParams;
// The scene / prefab name of a light anchor ("base", "middle", "top"), or NULL when out of range; and the reverse.
const char *LightAnchor_ToName(int anchor);
bool LightAnchor_FromName(const char *name, int *out_anchor);

// The values a new point light starts with: a warm lamp glow a few units across, on the ground under its entity. Its cone
// is off (angle 0); turning it on gives a soft cone pointing straight down.
LightComponentParams LightComponent_DefaultParams(void);
// Whether the light is a spot light (has a cone) and not a point light.
bool LightComponent_IsSpot(const LightComponent *light);
// The unit direction a spot light points along in its entity's own axes: x forward, z up, from (heading, pitch). The caller
// turns it by the entity's own orientation to get it in the world.
Vector3d LightComponent_LocalDirection(const LightComponent *light);
// The cosines of the cone's outer edge (the half-angle) and of its inner edge (where full brightness ends, softness of
// the angle in from the outer one), for LightCone_Factor and the shaders.
void LightCone_Cosines(const LightComponent *light, float *out_cos_outer, float *out_cos_inner);
// How much of a spot light reaches a point whose direction from the light makes an angle with the cone axis of cosine
// `cos_angle`: 1 inside the inner edge, 0 outside the outer one, smoothstep between (the shaders use the same rule).
float LightCone_Factor(float cos_outer, float cos_inner, float cos_angle);

// Initialise a light from params. Returns false when the anchor is unknown, a value is not finite, the radius is not in
// (0, LIGHT_RADIUS_MAX], the intensity not in [0, LIGHT_INTENSITY_MAX], the height offset beyond
// LIGHT_HEIGHT_OFFSET_MAX either way, or the falloff not in [0, LIGHT_FALLOFF_MAX].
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
    float height;      // Height of the light above the ground (Lighting_PointLightHeight)
    float radius;      // Reach in world units
    float falloff;     // 0 .. LIGHT_FALLOFF_MAX, how the light fades with distance (Lighting_FalloffReach)
    float red;
    float green;
    float blue;
    EntityId entity_id; // The entity carrying the light (its own body is not lit by it: SceneLight_WithoutPointLight)
    // A spot light's cone, in world-local space (all zero for a point light, which shines all round).
    bool spot;
    Vector3d direction; // Unit, the way the cone points
    float cone_outer_cos; // Cosine of the cone's half-angle: nothing shines beyond it
    float cone_inner_cos; // Cosine of the angle inside which the light is at full brightness
} ScenePointLight;

// The lighting a draw actually uses: a unit vector toward the sun plus the two brightness levels, and the point lights
// of the world. Resolved once per world per frame (Lighting_ResolveForWorld) and handed to the renderer, which never
// touches components.
typedef struct SceneLight
{
    Vector2d toward_sun; // Unit vector, world space
    float strength;
    float ambient;
    float sun_elevation; // Radians above the horizon; SCENE_SUN_OVERHEAD gives the flat sun (3D view only)
    int shade_bands; // Cel shading: 0 = smooth, else the face shade snaps to this many tones (the cel shading effect)
    // The world's ambient light per channel (its AMBIENCE, or the nearest ancestor's: colour x (1 - darkness), 0 .. 1;
    // 1 with none). Walls are kept out of the light map, so their shading applies the darkness itself.
    float ambient_red;
    float ambient_green;
    float ambient_blue;
    int point_count; // Point lights in `points` (lights in the same world as the walls)
    ScenePointLight points[SCENE_MAX_POINT_LIGHTS];
} SceneLight;

// The lighting of a world with no Sun anywhere above it: NONE. Ambient is 1 and strength 0, so every wall keeps the
// plain fill colour (the same as the roof) and the scene shows no lighting effects at all.
SceneLight SceneLight_Unlit(void);



// `light` without the point light carried by `entity_id`, for drawing that entity's own body (a light inside a lamp
// post would otherwise light the post from within, as if from behind its walls). The light is copied unchanged when it
// has no such point light.
SceneLight SceneLight_WithoutPointLight(const SceneLight *light, EntityId entity_id);

#endif
