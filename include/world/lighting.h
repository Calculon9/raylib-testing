#ifndef LIGHTING_H
#define LIGHTING_H
#include <stdbool.h>
#include "entities/light.h"
#include "physics/body2d.h" // Body2d
#include "world/universe.h"

// The lighting that applies to `world`: the Sun (SunComponent) of the world itself, else of the nearest ancestor world,
// else NONE (SceneLight_Unlit: no lighting effects). Removing the world's Sun leaves it to its ancestor's. Cheap: it walks
// the world's ancestors with one registry lookup per hop. A NULL world resolves against the root world. The result also
// lists the live point lights in the world itself (up to SCENE_MAX_POINT_LIGHTS), which shade and rim-light its walls;
// lights in other worlds do not.
SceneLight Lighting_ResolveForWorld(const Universe *universe, const World *world);

// The id of the world whose Sun Lighting_ResolveForWorld would use for `world` (itself or the nearest ancestor), or
// INVALID_ENTITY_ID when the scene is unlit. A NULL world means the root. This id is the sun's identity: worlds that
// return the same id share one sun (and one sun-shadow map).
EntityId Lighting_FindSunWorldId(const Universe *universe, const World *world);

// The height above the ground of a point light carried by `entity`: the entity's height off the ground (z), plus its
// anchor's height up the entity's extrusion (BASE 0, MIDDLE half, TOP all of it; 0 without an extrusion), plus the
// light's height offset; never below the ground. The one rule for walls, the ground pool, shadows and the editor mark.
float Lighting_PointLightHeight(const LightComponent *light, const Body2d *entity);
// Give `point` the cone of a spot light carried by a 2D `entity` (its direction in world axes); a point light is left
// as it is. The 2D light map and the wall shading both use it.
void Lighting_SetSpotCone2d(ScenePointLight *point, const LightComponent *light, const Body2d *entity);
// How much of a point light reaches a point `distance` away (3D distance), for a light of `radius` and `falloff`
// (0 .. LIGHT_FALLOFF_MAX): 1 at the light, 0 at the radius and beyond. With t = distance / radius, falloff 0 is the
// straight line 1 - t (how lights always looked) and falloff 1 is (1 - t^2)^2, a rounded core that eases to zero at the
// radius with no visible edge; between them the two are blended. The lit-solid shader (lit_solid.fs, LightReach) uses the
// same rule, so a light looks the same on walls, on the ground and in the 2D light map.
float Lighting_FalloffReach(float distance, float radius, float falloff);

// True when `light_id` is a point light that gives light: a live entity's POINT light with some intensity, not carried
// by a world (a world's own light is its sun). Its light and entity are returned through the out pointers (either may
// be NULL). The one test shared by the light map and the wall shading.
bool Lighting_IsLivePointLight(EntityId light_id, const LightComponent **out_light, const Body2d **out_entity);

// ---- Ground shadows of point lights ----------------------------------------------------------
// A solid (a visible entity drawn with an extrusion) blocks a point light on the ground of its world. The shadow is
// handed out as convex regions of ground (world-local points) that together cover it; regions may overlap, so a
// consumer paints them in a way that does not darken twice (the 2D light map paints them black, the 3D view marks them).
// The one rule for both views.

// Most points in one shadow region.
#define LIGHT_SHADOW_MAX_POINTS 16

// Receives one convex shadow region (`count` world-local points in order) with the caller's `context`.
typedef void (*LightShadowRegionFn)(const Vector2d *region, int count, void *context);

// True when some solid in `world` casts a shadow on the ground from a point light at `centre` (world-local), `height`
// above the ground, reaching `radius`.
bool Lighting_LightCastsShadows(const World *world, Vector2d centre, float height, float radius);

// Hand every shadow region of the solids in `world` for that light to `region_fn`.
void Lighting_ForEachShadowRegion(const World *world, Vector2d centre, float height, float radius,
                                  LightShadowRegionFn region_fn, void *context);

#endif
