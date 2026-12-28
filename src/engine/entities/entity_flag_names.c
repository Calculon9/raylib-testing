// Name tables for the entity flag and enum types (roles, capabilities, constraints, launcher aim mode, damage
// type, relation type). Each table is the single source of truth for its type's stable lower-case names in both
// directions: the prefab loader, projectile templates and scene codec read names through the *FromName
// functions, and the scene writer emits them through *ToName / *Flags_ToNames. The lookup helpers come from
// common/flag_names.h. Declarations live in entities/prefab_json.h.
#include "entities/prefab_json.h"
#include "common/flag_names.h" // FlagName tables and lookups

// Role name table: the single source of truth for role names in both directions (prefab/template/scene
// reading and scene writing).
static const FlagName s_role_names[] = {
	{"wall", ENTITY_ROLE_WALL},
	{"body", ENTITY_ROLE_BODY},
	{"newtonoid", ENTITY_ROLE_BODY}, // legacy name for body (older scenes, prefabs and templates)
	{"projectile", ENTITY_ROLE_PROJECTILE},
	{"effect", ENTITY_ROLE_EFFECT},
	{"camera", ENTITY_ROLE_CAMERA}};

// Look up one role name (case-sensitive, lower-case). Returns true and the bit when known.
bool EntityRoleFromName(const char *lower_name, EntityRoleFlags *out_bit)
{
	int bit = 0;
	if (!out_bit || !FlagNames_Find(s_role_names, sizeof s_role_names / sizeof s_role_names[0], lower_name, &bit))
	{
		return false;
	}
	*out_bit = (EntityRoleFlags)bit;
	return true;
}

// Write the names of every role bit set in `roles` into out_names; returns the count written.
size_t EntityRoleFlags_ToNames(EntityRoleFlags roles, const char **out_names, size_t capacity)
{
	return FlagNames_Collect(s_role_names, sizeof s_role_names / sizeof s_role_names[0], (int)roles, out_names, capacity);
}

// Capability and constraint name tables. One source of truth for the prefab "flags" block and the
// projectile templates (which read them through EntityCapabilityFromName / EntityConstraintFromName).
// The tables are exported (see prefab_json.h) so the prefab loader can parse a whole name array against them.
const FlagName g_entity_capability_names[] = {
	{"damageable", ENTITY_CAPABILITY_DAMAGEABLE},
	{"velocity_aligned", ENTITY_CAPABILITY_VELOCITY_ALIGNED},
	{"affect_owner", ENTITY_CAPABILITY_AFFECT_OWNER},
	{"sensor", ENTITY_CAPABILITY_SENSOR}};
const size_t g_entity_capability_name_count = sizeof g_entity_capability_names / sizeof g_entity_capability_names[0];

const FlagName g_entity_constraint_names[] = {
	{"pinned", ENTITY_CONSTRAINT_PINNED},
	{"position_locked", ENTITY_CONSTRAINT_PINNED}, // legacy name for pinned
	{"static", ENTITY_CONSTRAINT_STATIC},
	{"no_contact_response", ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE}};
const size_t g_entity_constraint_name_count = sizeof g_entity_constraint_names / sizeof g_entity_constraint_names[0];

// Look up one capability name (lower-case). Returns true and the bit when known.
bool EntityCapabilityFromName(const char *lower_name, EntityCapabilityFlags *out_bit)
{
	int bit = 0;
	if (!out_bit || !FlagNames_Find(g_entity_capability_names, g_entity_capability_name_count, lower_name, &bit))
	{
		return false;
	}
	*out_bit = (EntityCapabilityFlags)bit;
	return true;
}

// Look up one constraint name (lower-case, including the legacy alias). Returns true and the bit when known.
bool EntityConstraintFromName(const char *lower_name, EntityConstraintFlags *out_bit)
{
	int bit = 0;
	if (!out_bit || !FlagNames_Find(g_entity_constraint_names, g_entity_constraint_name_count, lower_name, &bit))
	{
		return false;
	}
	*out_bit = (EntityConstraintFlags)bit;
	return true;
}

// Reverse direction for the scene writer: canonical names of the capability / constraint bits set (the legacy
// "position_locked" alias is never emitted). Return the number of names written (at most `capacity`).
size_t EntityCapabilityFlags_ToNames(EntityCapabilityFlags flags, const char **out_names, size_t capacity)
{
	return FlagNames_Collect(g_entity_capability_names, g_entity_capability_name_count,
							 (int)flags, out_names, capacity);
}

// As above for constraint bits.
size_t EntityConstraintFlags_ToNames(EntityConstraintFlags flags, const char **out_names, size_t capacity)
{
	return FlagNames_Collect(g_entity_constraint_names, g_entity_constraint_name_count,
							 (int)flags, out_names, capacity);
}

// Launcher aim mode names ("local" | "cursor" | "target"), one table for the prefab reader and the scene codec.
static const FlagName s_aim_mode_names[] = {
	{"local", LAUNCHER_AIM_LOCAL},
	{"cursor", LAUNCHER_AIM_CURSOR},
	{"target", LAUNCHER_AIM_TARGET}};

// Name of an aim mode, or NULL when out of range.
const char *LauncherAimMode_ToName(LauncherAimMode mode)
{
	return FlagNames_NameOf(s_aim_mode_names, sizeof s_aim_mode_names / sizeof s_aim_mode_names[0], (int)mode);
}

// Aim mode from a lower-case name. Returns false for an unknown name.
bool LauncherAimMode_FromName(const char *lower_name, LauncherAimMode *out_mode)
{
	int value = 0;
	if (!out_mode || !FlagNames_Find(s_aim_mode_names, sizeof s_aim_mode_names / sizeof s_aim_mode_names[0], lower_name, &value))
	{
		return false;
	}
	*out_mode = (LauncherAimMode)value;
	return true;
}

// Launcher fire mode names ("single" | "automatic"), one table for the prefab reader and the scene codec.
static const FlagName s_fire_mode_names[] = {
	{"single", LAUNCHER_FIRE_SINGLE},
	{"automatic", LAUNCHER_FIRE_AUTOMATIC}};
// Name of a fire mode, or NULL when out of range.
const char *LauncherFireMode_ToName(LauncherFireMode mode)
{
	return FlagNames_NameOf(s_fire_mode_names, sizeof s_fire_mode_names / sizeof s_fire_mode_names[0], (int)mode);
}
// Fire mode from a lower-case name. Returns false for an unknown name.
bool LauncherFireMode_FromName(const char *lower_name, LauncherFireMode *out_mode)
{
	int value = 0;
	if (!out_mode || !FlagNames_Find(s_fire_mode_names, sizeof s_fire_mode_names / sizeof s_fire_mode_names[0], lower_name, &value))
	{
		return false;
	}
	*out_mode = (LauncherFireMode)value;
	return true;
}
// Damage type names (only PHYSICAL exists today).
static const FlagName s_damage_type_names[] = {
	{"physical", DAMAGE_TYPE_PHYSICAL}};

// Name of a damage type, or NULL when out of range.
const char *DamageType_ToName(DamageType type)
{
	return FlagNames_NameOf(s_damage_type_names, sizeof s_damage_type_names / sizeof s_damage_type_names[0], (int)type);
}

// Damage type from a lower-case name. Returns false for an unknown name.
bool DamageType_FromName(const char *lower_name, DamageType *out_type)
{
	int value = 0;
	if (!out_type || !FlagNames_Find(s_damage_type_names, sizeof s_damage_type_names / sizeof s_damage_type_names[0], lower_name, &value))
	{
		return false;
	}
	*out_type = (DamageType)value;
	return true;
}

// Relation type names. The scene writer uses these stable lower-case names (RelationType_ToString is a display
// label and stays as it is).
static const FlagName s_relation_type_names[] = {
	{"none", RELATION_NONE},
	{"portal_linked", RELATION_PORTAL_LINKED},
	{"gear_meshed", RELATION_GEAR_MESHED},
	{"parent_child", RELATION_PARENT_CHILD},
	{"owner", RELATION_OWNER}};

// Name of a relation type, or NULL when out of range.
const char *RelationType_ToName(RelationType type)
{
	return FlagNames_NameOf(s_relation_type_names, sizeof s_relation_type_names / sizeof s_relation_type_names[0], (int)type);
}

// Relation type from a lower-case name. Returns false for an unknown name.
bool RelationType_FromName(const char *lower_name, RelationType *out_type)
{
	int value = 0;
	if (!out_type || !FlagNames_Find(s_relation_type_names, sizeof s_relation_type_names / sizeof s_relation_type_names[0], lower_name, &value))
	{
		return false;
	}
	*out_type = (RelationType)value;
	return true;
}
