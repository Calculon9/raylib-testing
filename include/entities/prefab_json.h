#ifndef PREFAB_JSON_H
#define PREFAB_JSON_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "entities/entity_flags.h"

// JSON reading helpers shared by the prefab loader (entities/entity_prefab_loader.c) and the projectile
// template loader (combat/projectile_templates.c), so both follow the same number, role and name rules.

// Read a finite JSON number in [minimum, maximum] and convert it to a float. Returns false otherwise.
bool ReadPrefabFloat(const cJSON *value, double minimum, double maximum, float *out_value);

// Read one named numeric member of a JSON object with the same range rules. Returns false when absent or invalid.
bool ReadPrefabFloatMember(const cJSON *object, const char *name, double minimum, double maximum, float *out_value);

// Map an array of role names ("wall", "newtonoid", "projectile", "effect", "camera") to role bits.
// Returns false when the value is not an array of known role names.
bool ReadEntityRoles(const cJSON *array, EntityRoleFlags *out_roles);

// Copy a string into a lower-case buffer so names can be matched case-insensitively with strcmp.
// Returns false when the source is NULL or does not fit.
bool CopyLowercase(const char *source, char *out_buffer, size_t buffer_size);

#endif
