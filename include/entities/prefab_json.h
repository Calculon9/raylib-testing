#ifndef PREFAB_JSON_H
#define PREFAB_JSON_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "common/flag_names.h" // FlagName
#include "entities/entity_flags.h"
#include "entities/sprite.h" // SpriteComponentParams
#include "entities/launcher_component.h" // LauncherAimMode
#include "entities/damage.h" // DamageType
#include "entities/entity_components.h" // RelationType
#include "math/geometry.h"   // PolygonShape

// JSON reading helpers shared by the prefab loader (entities/entity_prefab_loader.c) and the projectile
// template loader (combat/projectile_templates.c), so both follow the same number, role and name rules.

// Read a finite JSON number in [minimum, maximum] and convert it to a float. Returns false otherwise.
bool ReadPrefabFloat(const cJSON *value, double minimum, double maximum, float *out_value);

// Read one named numeric member of a JSON object with the same range rules. Returns false when absent or invalid.
bool ReadPrefabFloatMember(const cJSON *object, const char *name, double minimum, double maximum, float *out_value);

// Map an array of role names ("wall", "body", "projectile", "effect", "camera") to role bits.
// Returns false when the value is not an array of known role names.
bool ReadEntityRoles(const cJSON *array, EntityRoleFlags *out_roles);

// Look up a lower-case capability or constraint name ("sensor", "static", "pinned" ...). Returns true and the bit
// when the name is known. Shared so prefabs and projectile templates accept exactly the same names.
bool EntityCapabilityFromName(const char *lower_name, EntityCapabilityFlags *out_bit);
bool EntityConstraintFromName(const char *lower_name, EntityConstraintFlags *out_bit);
// The capability and constraint name tables themselves (entities/entity_flag_names.c), for parsing a whole array
// of names in one pass (the prefab "flags" block). Prefer the *FromName lookups for a single name.
extern const FlagName g_entity_capability_names[];
extern const size_t g_entity_capability_name_count;
extern const FlagName g_entity_constraint_names[];
extern const size_t g_entity_constraint_name_count;
// The name tables and lookups below are defined in entities/entity_flag_names.c.
// Look up one role name ("wall", "body", "projectile", "effect", "camera"). Returns true and the bit when known.
bool EntityRoleFromName(const char *lower_name, EntityRoleFlags *out_bit);

// Reverse direction (scene writer): write the canonical name of every bit set into out_names (at most capacity) and
// return the count. The legacy constraint alias "position_locked" is never written. The strings are static.
size_t EntityRoleFlags_ToNames(EntityRoleFlags roles, const char **out_names, size_t capacity);
size_t EntityCapabilityFlags_ToNames(EntityCapabilityFlags flags, const char **out_names, size_t capacity);
size_t EntityConstraintFlags_ToNames(EntityConstraintFlags flags, const char **out_names, size_t capacity);

// Plain-enum name tables, forward and reverse. ToName returns a static string, or NULL for an out-of-range value;
// FromName takes a lower-case name and returns false (leaving *out untouched) when unknown.
const char *LauncherAimMode_ToName(LauncherAimMode mode);
bool LauncherAimMode_FromName(const char *lower_name, LauncherAimMode *out_mode);
const char *LauncherFireMode_ToName(LauncherFireMode mode);
bool LauncherFireMode_FromName(const char *lower_name, LauncherFireMode *out_mode);
const char *DamageType_ToName(DamageType type);
bool DamageType_FromName(const char *lower_name, DamageType *out_type);
// Stable lower-case relation names for saves (RelationType_ToString stays the upper-case display label).
const char *RelationType_ToName(RelationType type);
bool RelationType_FromName(const char *lower_name, RelationType *out_type);

// Read the optional booleans "visible" and "selectable" of a JSON object. A member set to false ORs its status bit
// (ENTITY_STATUS_FLAG_VISIBLE / _SELECTABLE) into *out_status_clear, the flags to clear on the new entity; true or
// absent changes nothing (both are on by default). Returns false when a present member is not a boolean.
bool ReadEntityPresentation(const cJSON *object, EntityStatusFlags *out_status_clear);

// Copy a string into a lower-case buffer so names can be matched case-insensitively with strcmp.
// Returns false when the source is NULL or does not fit.
bool CopyLowercase(const char *source, char *out_buffer, size_t buffer_size);

// Parse a polygon hit-box block {"type": "polygon", "vertices": [[x, y], ...]} (local space, +x forward) into a clean,
// convex, CCW polygon centred on its area centroid (out_shape->centroid_shift records the move). Concave input warns
// and becomes its convex hull. Returns false (with a warning naming 'label') when invalid. Shared by prefabs and templates.
bool ParsePrefabPolygon(const cJSON *shape, const char *label, PolygonShape *out_shape);
// Parse a "sprite" block: texture_path (required), size, offset (default {0,0}) and tint (default white).
// "size" is required when default_size is NULL; otherwise an absent size takes *default_size. A present
// but malformed value is an error. Only reads JSON: the texture is NOT loaded here. Returns false on any error.
bool ParsePrefabSprite(const cJSON *sprite, const Vector2d *default_size, SpriteComponentParams *out_params);
#endif
