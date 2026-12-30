/**********************************************************************************************
*
SCENE BODY PREFAB
*
A 3D body prefab is a file {"schema_version":1,"prefab_id":"3d_x","body":{<scene body record>}}: the body record is
exactly the one the scene codec writes for a body (persistence/scene_body3d_codec.c), so one codec serves scenes and
prefabs. The record's "sid" is ignored (any value from 1 up).
*
**********************************************************************************************/
#ifndef SCENE_BODY_PREFAB_H
#define SCENE_BODY_PREFAB_H
#include <stdbool.h>
#include "cJSON.h"
#include "entities/entity_id.h"
#include "math/cvectors2d.h"
#include "world/world.h"
#include "physics/body3d.h" // Body3d (SceneBodyPrefab_SaveBody)
// Whether `body` is a valid body record (no live state is touched; the reason is logged when it is not).
bool SceneBodyPrefab_Validate(const cJSON *body);
// Create the body described by `body` in the 3D world `world`, standing on its floor at `floor_point` (the world's local
// x and y). Returns its id (components attached, awake unless saved asleep), or INVALID_ENTITY_ID when the world is not
// 3D or the body could not be made or placed.
EntityId SceneBodyPrefab_Spawn(World3d *world, const cJSON *body, Vector2d floor_point);
// Write the 3D body `body_id` as a body prefab file at `path` (see the file layout above) with `prefab_id` inside it. The
// saved body is a template: position, turn, velocity, spin and sleep are reset, and components that refer to other
// objects (projectile) are left out. False (nothing written) when the body is not found or the write fails.
bool SceneBodyPrefab_Save(EntityId body_id, const char *prefab_id, const char *path);
// The same for a body that need not be in a world: `body` itself, its components read from the registry under its id.
bool SceneBodyPrefab_SaveBody(const Body3d *body, const char *prefab_id, const char *path);
#endif
