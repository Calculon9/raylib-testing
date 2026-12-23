#ifndef ENTITY_PREFAB_LOADER_H
#define ENTITY_PREFAB_LOADER_H
#include "cJSON.h"
#include "entities/entity_factory.h"
// Load a supported JSON prefab into the creation parameters consumed by EntityFactory (false for a body prefab).
bool EntityPrefab_LoadFile(const char *file_path, EntityCreateParams *out_params);
// Load a prefab of either kind. A 2D prefab fills `out_params` and sets `*out_body` to NULL. A body prefab (a top-level
// "body" object, see persistence/scene_body_prefab.h) zeroes `out_params` and returns its validated body record in
// `*out_body`, which the caller owns and frees with cJSON_Delete. False (nothing modified) on any failure.
bool EntityPrefab_LoadAny(const char *file_path, EntityCreateParams *out_params, cJSON **out_body);
// Whether a 2D entity can be saved as a prefab: not a portal, rotor or gear, and an outline of 3 to MAX_SHAPE_VERTICES vertices.
bool EntityPrefab_IsSavable(const Newtonoid2d *entity);
// Save a live 2D entity as the prefab `prefab_id` at `path`: its outline as a polygon, mass, restitution, friction,
// gravity scale, line width, emissive, flags, extrusion and material (see entity_prefab_writer.c). False (nothing written)
// for a portal, rotor or gear entity, an outline of fewer than 3 or more than MAX_SHAPE_VERTICES vertices, or a failed write.
bool EntityPrefab_SaveEntity(const Newtonoid2d *entity, const char *prefab_id, const char *path);
#endif