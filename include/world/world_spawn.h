/**********************************************************************************************
*
WORLD SPAWN MODULE
*
The one place a new body is made in a world by the editor: the spawn tool, the create menu and the create button all
arrive here through the command queue (CMD_SPAWN_PREFAB, CMD_CREATE_ENTITY). A body is made in the world it is asked
for, of that world's own kind, and nothing is converted: a 2D body (an entity prefab, "2d_*", or create params) goes in a
2D world, a 3D body (a body prefab, "3d_*") stands on a 3D world's floor. Anything else is refused with a short reason
for the status line. Paste (persistence/scene_fragment.h) follows the same rule.
*
**********************************************************************************************/
#ifndef WORLD_SPAWN_H
#define WORLD_SPAWN_H
#include "entities/entity_factory.h" // EntityCreateParams
#include "math/cvectors2d.h"
#include "world/world.h"
// Make the 2D body `params` describes in the 2D world `world`, at params->physics.anchor_position (the world's own frame).
// Returns its id, or INVALID_ENTITY_ID with *out_reason (when given) set: the world is 3D, or there is no room there (an
// absent cell, outside the grid, a full cell).
EntityId WorldSpawn_Body2d(World *world, const EntityCreateParams *params, const char **out_reason);
// Make catalogue prefab `prefab_index` in `world` at `local_point` (the world's own x and y): a 2D prefab as
// WorldSpawn_Body2d does, a 3D prefab standing on the floor of a 3D world. Returns its id, or INVALID_ENTITY_ID with
// *out_reason (when given) set: the prefab is gone, it is made for the other kind of world, or there is no room there.
EntityId WorldSpawn_Prefab(World *world, int prefab_index, Vector2d local_point, const char **out_reason);
#endif // WORLD_SPAWN_H
