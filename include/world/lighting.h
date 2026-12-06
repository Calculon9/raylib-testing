#ifndef LIGHTING_H
#define LIGHTING_H
#include <stdbool.h>
#include "entities/light.h"
#include "physics/newtonoid.h" // Newtonoid2d
#include "world/universe.h"

// The lighting that applies to `world`: the light entity (an entity with a LightComponent) in the world itself, else in the
// nearest ancestor world, else in the root world, else NONE (SceneLight_Unlit: no lighting effects). Entities that are dead
// or awaiting deletion are ignored, so deleting the sun leaves the scene unlit. Cheap: it walks a short list of lights and the
// world's ancestors. A NULL world resolves against the root world. The result also lists the live point lights in the
// world itself (up to SCENE_MAX_POINT_LIGHTS), which shade and rim-light its walls; lights in other worlds do not.
SceneLight Lighting_ResolveForWorld(const Universe *universe, const World2d *world);

// The id of the light entity Lighting_ResolveForWorld would use for `world`, or INVALID_ENTITY_ID when the scene is
// unlit. Lets the UI say which sun a world is lit by.
EntityId Lighting_FindLightEntity(const Universe *universe, const World2d *world);

// The height above the ground of a point light carried by `entity`: the entity's height off the ground (z), plus its
// anchor's height up the entity's extrusion (BASE 0, MIDDLE half, TOP all of it; 0 without an extrusion), plus the
// light's height offset; never below the ground. The one rule for walls, the ground pool, shadows and the editor mark.
float Lighting_PointLightHeight(const LightComponent *light, const Newtonoid2d *entity);

// True when `light_id` is a point light that gives light: a live entity's POINT light with some intensity, not carried
// by a world (a world's own light is its sun). Its light and entity are returned through the out pointers (either may
// be NULL). The one test shared by the light map and the wall shading.
bool Lighting_IsLivePointLight(EntityId light_id, const LightComponent **out_light, const Newtonoid2d **out_entity);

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
bool Lighting_LightCastsShadows(const World2d *world, Vector2d centre, float height, float radius);

// Hand every shadow region of the solids in `world` for that light to `region_fn`.
void Lighting_ForEachShadowRegion(const World2d *world, Vector2d centre, float height, float radius,
                                  LightShadowRegionFn region_fn, void *context);

#endif
