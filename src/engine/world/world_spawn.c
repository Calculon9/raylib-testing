/**********************************************************************************************
*
WORLD SPAWN MODULE (implementation)
*
A 2D body is made by the entity factory in the asked-for 2D world (EntityFactory_Spawn, which refuses an absent cell);
a 3D body by the body prefab codec, standing on the floor (SceneBodyPrefab_Spawn). The kind check comes first, so a
refusal names the real reason. See world/world_spawn.h.
*
**********************************************************************************************/
#include "world/world_spawn.h"
#include "entities/entity_catalogue.h"      // Catalogue_GetParams / GetBody / GetWorldKind
#include "persistence/scene_body_prefab.h" // SceneBodyPrefab_Spawn
#include "world/world2d.h"                 // World2d (EntityFactory_Spawn's world)
#include "world/world3d.h"                 // World3d (SceneBodyPrefab_Spawn's world)
#include "entities/entity_registry.h"      // A spawned body's name (LABEL)
// Set the refusal reason for the caller, when it asked for one, and return INVALID_ENTITY_ID.
static EntityId Refuse(const char **out_reason, const char *reason)
{
    if (out_reason)
    {
        *out_reason = reason;
    }
    return INVALID_ENTITY_ID;
}
// The reason a body made for `kind` does not fit a world of the other kind.
static const char *WrongKindReason(WorldKind kind)
{
    return kind == WORLD_KIND_3D ? "3D prefabs go in 3D worlds" : "2D bodies go in 2D worlds";
}
EntityId WorldSpawn_Body2d(World *world, const EntityCreateParams *params, const char **out_reason)
{
    if (out_reason)
    {
        *out_reason = NULL;
    }
    World2d *world_2d = world ? World_As2d(world) : NULL;
    if (!params || !world)
    {
        return Refuse(out_reason, "Nothing to create here");
    }
    if (!world_2d)
    {
        return Refuse(out_reason, WrongKindReason(WORLD_KIND_2D));
    }
    const EntityId id = EntityFactory_Spawn(world_2d, params, world->grid_space.object.id);
    return id != INVALID_ENTITY_ID ? id : Refuse(out_reason, "No room there");
}
// Name a body just made from catalogue prefab prefab_index after it (LabelComponent_InitialiseFromPrefabId), unless it came
// with a name of its own (a prefab record may carry a label).
static void NameFromPrefab(EntityId id, int prefab_index)
{
    LabelComponent label;
    if (id != INVALID_ENTITY_ID && !EntityRegistry_GetLabel(id) &&
        LabelComponent_InitialiseFromPrefabId(&label, Catalogue_GetId(prefab_index)))
    {
        EntityRegistry_AttachLabel(id, &label);
    }
}
EntityId WorldSpawn_Prefab(World *world, int prefab_index, Vector2d local_point, const char **out_reason)
{
    if (out_reason)
    {
        *out_reason = NULL;
    }
    const EntityCreateParams *params = Catalogue_GetParams(prefab_index);
    if (!world || !params)
    {
        return Refuse(out_reason, "That prefab is no longer in the catalogue");
    }
    const WorldKind prefab_kind = Catalogue_GetWorldKind(prefab_index);
    if (prefab_kind != world->kind)
    {
        return Refuse(out_reason, WrongKindReason(prefab_kind));
    }
    if (prefab_kind == WORLD_KIND_3D)
    {
        const EntityId id = SceneBodyPrefab_Spawn(World_As3d(world), Catalogue_GetBody(prefab_index), local_point);
        NameFromPrefab(id, prefab_index);
        return id != INVALID_ENTITY_ID ? id : Refuse(out_reason, "No room there");
    }
    // A 2D prefab: a copy of its params at the point. The shallow copy aliases no heap buffer (a prefab's outline array is
    // never filled; the factory builds the shape).
    EntityCreateParams placed = *params;
    placed.physics.anchor_position = local_point;
    const EntityId id = WorldSpawn_Body2d(world, &placed, out_reason);
    NameFromPrefab(id, prefab_index);
    return id;
}
