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

// True when `light_id` is a point light that gives light: a live entity's POINT light with some intensity, not carried
// by a world (a world's own light is its sun). Its light and entity are returned through the out pointers (either may
// be NULL). The one test shared by the light map and the wall shading.
bool Lighting_IsLivePointLight(EntityId light_id, const LightComponent **out_light, const Newtonoid2d **out_entity);

#endif
