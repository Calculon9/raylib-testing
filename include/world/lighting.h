#ifndef LIGHTING_H
#define LIGHTING_H
#include "entities/light.h"
#include "world/universe.h"

// The lighting that applies to `world`: the light entity (an entity with a LightComponent) in the world itself, else in the
// nearest ancestor world, else in the root world, else the built-in default (SceneLight_Default). Entities that are dead
// or awaiting deletion are ignored, so deleting the sun falls back cleanly. Cheap: it walks a short list of lights and the
// world's ancestors. A NULL world resolves against the root world.
SceneLight Lighting_ResolveForWorld(const Universe *universe, const World2d *world);

// The id of the light entity Lighting_ResolveForWorld would use for `world`, or INVALID_ENTITY_ID when the built-in default
// applies. Lets the UI say which sun a world is lit by.
EntityId Lighting_FindLightEntity(const Universe *universe, const World2d *world);

#endif
