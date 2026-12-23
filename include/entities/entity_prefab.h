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
#endif