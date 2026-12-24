/**********************************************************************************************
*
ENTITY PREFAB WRITER
*
Writes a live 2D entity as a prefab file in the format entity_prefab_loader.c reads: the footprint as a polygon
(components.physics.shape) with its mass, restitution, friction and gravity scale, the outline width and emissive
brightness, the flag names, the extrusion (the solid's height and profile) and a material (the entity's own slots, or
one slot in its fill colour). Sprite, health, light and launcher components are not saved.
*
**********************************************************************************************/
#include <math.h>
#include <stdio.h>
#include "cJSON.h"
#include "colour/colour.h"
#include "common/log.h"
#include "entities/entity_prefab.h"
#include "entities/entity_registry.h"
#include "entities/extrusion.h"
#include "entities/material.h"
#include "entities/prefab_json.h" // EntityRoleFlags_ToNames and the other flag-name helpers
#include "filesystem/filesystem.h"
#include "persistence/collider2d_json.h"
#include "system/texture_registry.h"
// A number rounded to six decimals so the file reads "0.1" rather than the float's long expansion.
static cJSON *RoundedNumber(float value)
{
    return cJSON_CreateNumber(round((double)value * 1000000.0) / 1000000.0);
}
// A colour as the "#RRGGBB[AA]" text the loader reads.
static cJSON *ColourText(ColourRgba colour)
{
    char text[16];
    Colour_FormatText(colour, text, sizeof text);
    return cJSON_CreateString(text);
}
// A JSON array of strings from flag names.
static cJSON *NameArray(const char *const *names, size_t count)
{
    return cJSON_CreateStringArray(names, (int)count);
}
// The "flags" block: roles, collision mask, capabilities and constraints by name, and visible / selectable when off.
static cJSON *BuildFlags(const Newtonoid2d *entity)
{
    cJSON *flags = cJSON_CreateObject();
    const char *names[16];
    size_t count = EntityRoleFlags_ToNames(entity->roles, names, sizeof names / sizeof names[0]);
    cJSON_AddItemToObject(flags, "roles", NameArray(names, count));
    count = EntityRoleFlags_ToNames(entity->collision_role_mask, names, sizeof names / sizeof names[0]);
    cJSON_AddItemToObject(flags, "collides_with", NameArray(names, count));
    count = EntityCapabilityFlags_ToNames(entity->capabilities, names, sizeof names / sizeof names[0]);
    cJSON_AddItemToObject(flags, "capabilities", NameArray(names, count));
    count = EntityConstraintFlags_ToNames(entity->constraints, names, sizeof names / sizeof names[0]);
    cJSON_AddItemToObject(flags, "constraints", NameArray(names, count));
    // The loader clears a status flag only for an explicit false, so only an off flag is written.
    if (!(entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE))
    {
        cJSON_AddFalseToObject(flags, "visible");
    }
    if (!(entity->status_flags & ENTITY_STATUS_FLAG_SELECTABLE))
    {
        cJSON_AddFalseToObject(flags, "selectable");
    }
    return flags;
}
// One material slot in prefab keys. An untextured slot with no colour shows the entity's fill colour, so that colour is
// written into it (the prefab has no other place for the fill).
static cJSON *BuildMaterialSlot(const MaterialSlot *slot, ColourRgba fill)
{
    cJSON *json = cJSON_CreateObject();
    const char *path = TextureRegistry_GetPath(slot->texture_id);
    if (path && path[0] != '\0')
    {
        cJSON_AddStringToObject(json, "texture_path", path);
    }
    const char *mapping = MaterialMapping_ToName((MaterialMapping)slot->mapping);
    cJSON_AddStringToObject(json, "mapping", mapping ? mapping : "stretch");
    cJSON_AddItemToObject(json, "tile_size", RoundedNumber(slot->tile_size));
    cJSON_AddItemToObject(json, "tint", ColourText(slot->tint));
    if (slot->colour.a > 0)
    {
        cJSON_AddItemToObject(json, "colour", ColourText(slot->colour));
    }
    else if (!path || path[0] == '\0')
    {
        cJSON_AddItemToObject(json, "colour", ColourText(fill));
    }
    cJSON_AddBoolToObject(json, "top", (slot->covers & MATERIAL_COVERS_TOP) != 0);
    cJSON_AddBoolToObject(json, "all_walls", (slot->covers & MATERIAL_COVERS_ALL_WALLS) != 0);
    cJSON *walls = cJSON_AddArrayToObject(json, "walls");
    for (int wall = 0; wall < 64; wall++)
    {
        if ((slot->walls >> wall) & 1u)
        {
            cJSON_AddItemToArray(walls, cJSON_CreateNumber(wall));
        }
    }
    return json;
}
// The "material" block: the entity's slots, or one slot in its fill colour when it has none.
static cJSON *BuildMaterial(const Newtonoid2d *entity)
{
    cJSON *material = cJSON_CreateObject();
    cJSON *slots = cJSON_AddArrayToObject(material, "slots");
    const MaterialComponent *own = EntityRegistry_GetMaterial(entity->id);
    if (own && own->slot_count > 0)
    {
        for (int i = 0; i < own->slot_count; i++)
        {
            cJSON_AddItemToArray(slots, BuildMaterialSlot(&own->slots[i], entity->fill_colour));
        }
    }
    else
    {
        MaterialSlot plain = {.tint = {255, 255, 255, 255}, .tile_size = MATERIAL_DEFAULT_TILE_SIZE,
                              .mapping = MATERIAL_MAPPING_STRETCH,
                              .covers = MATERIAL_COVERS_TOP | MATERIAL_COVERS_ALL_WALLS,
                              .texture_id = INVALID_TEXTURE_ID};
        cJSON_AddItemToArray(slots, BuildMaterialSlot(&plain, entity->fill_colour));
    }
    return material;
}
// Whether `entity` can be saved as a plain polygon prefab: not a portal, rotor or gear (the loader rejects a polygon
// beside them) and an outline of 3 to MAX_SHAPE_VERTICES vertices.
bool EntityPrefab_IsSavable(const Newtonoid2d *entity)
{
    if (!entity || EntityRegistry_HasComponent(entity->id, ENTITY_COMPONENT_PORTAL) ||
        EntityRegistry_HasComponent(entity->id, ENTITY_COMPONENT_ROTOR) ||
        EntityRegistry_HasComponent(entity->id, ENTITY_COMPONENT_GEAR))
    {
        return false;
    }
    const int count = entity->surface.surface_vectors.count;
    return count >= 3 && count <= MAX_SHAPE_VERTICES;
}
// Save `entity` as the prefab `prefab_id` at `path`. False (nothing written) when the entity is not savable
// (EntityPrefab_IsSavable) or the write fails.
bool EntityPrefab_SaveEntity(const Newtonoid2d *entity, const char *prefab_id, const char *path)
{
    if (!prefab_id || !path || !EntityPrefab_IsSavable(entity))
    {
        return false;
    }
    const LArray *outline = &entity->surface.surface_vectors;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", 1);
    cJSON_AddStringToObject(root, "prefab_id", prefab_id);
    cJSON_AddItemToObject(root, "line_width", RoundedNumber(entity->line_width));
    if (entity->emissive > 0.0f)
    {
        cJSON_AddItemToObject(root, "emissive", RoundedNumber(entity->emissive));
    }
    cJSON_AddItemToObject(root, "flags", BuildFlags(entity));
    cJSON *components = cJSON_AddObjectToObject(root, "components");
    // Physics: the local outline as a polygon, plus the material values (no pose or motion: a prefab is a template).
    cJSON *physics = cJSON_AddObjectToObject(components, "physics");
    cJSON *shape = cJSON_AddObjectToObject(physics, "shape");
    cJSON_AddStringToObject(shape, "type", "polygon");
    cJSON *vertices = cJSON_AddArrayToObject(shape, "vertices");
    for (int i = 0; i < outline->count; i++)
    {
        const Vector2d *vertex = (const Vector2d *)LArray_Get((LArray *)outline, i);
        const float pair[2] = {vertex ? vertex->x : 0.0f, vertex ? vertex->y : 0.0f};
        cJSON *item = cJSON_CreateArray();
        cJSON_AddItemToArray(item, RoundedNumber(pair[0]));
        cJSON_AddItemToArray(item, RoundedNumber(pair[1]));
        cJSON_AddItemToArray(vertices, item);
    }
    // Collider pieces beside the vertices, only when the user edited them (otherwise they are fitted on load).
    Collider2dJson_AddToObject(shape, &entity->collider);
    cJSON_AddItemToObject(physics, "mass", RoundedNumber(entity->mass));
    cJSON_AddItemToObject(physics, "restitution", RoundedNumber(entity->restitution));
    cJSON_AddItemToObject(physics, "friction", RoundedNumber(entity->friction));
    // The loader requires both vectors; a prefab starts at rest.
    cJSON_AddItemToObject(physics, "velocity", cJSON_CreateDoubleArray((double[]){0.0, 0.0}, 2));
    cJSON_AddItemToObject(physics, "acceleration", cJSON_CreateDoubleArray((double[]){0.0, 0.0}, 2));
    if (entity->gravity_scale != 1.0f)
    {
        cJSON_AddItemToObject(physics, "gravity_scale", RoundedNumber(entity->gravity_scale));
    }
    // Extrusion: the visual height and profile, when the entity has them.
    const ExtrusionComponent *extrusion = EntityRegistry_GetExtrusion(entity->id);
    if (extrusion)
    {
        cJSON *json = cJSON_AddObjectToObject(components, "extrusion");
        cJSON_AddItemToObject(json, "height", RoundedNumber(extrusion->height));
        const char *profile = ExtrusionProfile_ToName((ExtrusionProfile)extrusion->profile);
        cJSON_AddStringToObject(json, "profile", profile ? profile : "box");
        cJSON_AddItemToObject(json, "top_scale", RoundedNumber(extrusion->top_scale));
        cJSON_AddNumberToObject(json, "segments", extrusion->segments);
    }
    cJSON_AddItemToObject(components, "material", BuildMaterial(entity));
    char *text = cJSON_Print(root);
    const bool ok = text && FS_WriteFileText(path, text);
    cJSON_free(text);
    cJSON_Delete(root);
    if (!ok)
    {
        LOG_WARN("EntityPrefab_SaveEntity: could not write '%s'\n", path);
    }
    return ok;
}
