#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h> // snprintf
#include <ctype.h> // tolower
#include "math/helpers.h" // RADIANS_PER_DEGREE
#include <string.h>

#include "cJSON.h"
#include "colour/colour.h" // Colour_ParseText (colour names and hex)
#include "common/flag_names.h" // FlagName tables and lookups
#include "combat/projectile.h" // Projectile_TypeFromName
#include "entities/entity_prefab.h"
#include "entities/prefab_json.h" // Shared JSON read helpers (defined below)
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText
#include "persistence/collider2d_json.h" // Collider2dJson_Parse (a polygon shape's optional "pieces")
#include "persistence/scene_body_prefab.h" // SceneBodyPrefab_Validate (a body prefab's record)

// Size of the buffer holding a lower-cased launcher name (aim mode or projectile template).
#define PREFAB_NAME_BUFFER_SIZE 32

// Read a finite JSON number in range and convert it to a float.
bool ReadPrefabFloat(const cJSON *value, double minimum, double maximum,
							float *out_value)
{
	if (!cJSON_IsNumber(value) || !out_value || !isfinite(value->valuedouble) ||
		value->valuedouble < minimum || value->valuedouble > maximum ||
		value->valuedouble < -FLT_MAX || value->valuedouble > FLT_MAX)
	{
		return false;
	}

	*out_value = (float)value->valuedouble;
	return isfinite(*out_value);
}

// Read one named numeric member from a JSON object.
bool ReadPrefabFloatMember(const cJSON *object, const char *name,
								  double minimum, double maximum, float *out_value)
{
	return cJSON_IsObject(object) &&
		   ReadPrefabFloat(cJSON_GetObjectItemCaseSensitive(object, name),
						   minimum, maximum, out_value);
}

// Read a two-element numeric JSON array value as a vector.
static bool ReadPrefabVector2Value(const cJSON *array, Vector2d *out_vector)
{
	if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) != 2 || !out_vector)
	{
		return false;
	}

	float x = 0.0f;
	float y = 0.0f;
	if (!ReadPrefabFloat(cJSON_GetArrayItem(array, 0), -FLT_MAX, FLT_MAX, &x) ||
		!ReadPrefabFloat(cJSON_GetArrayItem(array, 1), -FLT_MAX, FLT_MAX, &y))
	{
		return false;
	}

	*out_vector = (Vector2d){x, y};
	return true;
}
// Read a named two-element numeric array member as a vector.
static bool ReadPrefabVector2(const cJSON *object, const char *name, Vector2d *out_vector)
{
	return ReadPrefabVector2Value(cJSON_GetObjectItemCaseSensitive(object, name), out_vector);
}
// Parse an authored polygon hit-box {"type": "polygon", "vertices": [[x, y], ...]} (shared by prefabs and
// projectile templates). Vertices are LOCAL (relative to the anchor, +x forward). Raw input may hold 3 to
// MAX_SHAPE_VERTICES points; Polygon_BuildHitbox hulls, winds, cleans and centres it. A concave outline warns
// and is replaced by its convex hull. Any other problem warns and returns false (the caller rejects the
// prefab or skips the template). *out_shape is only written on success. 'label' names the source in logs.
bool ParsePrefabPolygon(const cJSON *shape, const char *label, PolygonShape *out_shape)
{
	if (!cJSON_IsObject(shape) || !out_shape)
	{
		return false;
	}
	const cJSON *type = cJSON_GetObjectItemCaseSensitive(shape, "type");
	const cJSON *vertices = cJSON_GetObjectItemCaseSensitive(shape, "vertices");
	if (!cJSON_IsString(type) || strcmp(type->valuestring, "polygon") != 0 || !cJSON_IsArray(vertices))
	{
		LOG_WARN("%s: polygon shape needs type 'polygon' and a 'vertices' array.\n", label);
		return false;
	}
	// Cap the raw count up front so the stack array below is bounded.
	const int raw_count = cJSON_GetArraySize(vertices);
	if (raw_count < 3 || raw_count > MAX_SHAPE_VERTICES)
	{
		LOG_WARN("%s: polygon has %d vertices; it needs 3 to %d.\n", label, raw_count, MAX_SHAPE_VERTICES);
		return false;
	}
	Vector2d raw[MAX_SHAPE_VERTICES];
	for (int i = 0; i < raw_count; i++)
	{
		if (!ReadPrefabVector2Value(cJSON_GetArrayItem(vertices, i), &raw[i]))
		{
			LOG_WARN("%s: polygon vertex %d is not a finite [x, y] pair.\n", label, i);
			return false;
		}
	}
	bool was_concave = false;
	PolygonShape result = {0};
	if (!Polygon_BuildHitbox(raw, raw_count, &result, &was_concave))
	{
		LOG_WARN("%s: polygon is degenerate (fewer than 3 distinct points or zero area).\n", label);
		return false;
	}
	if (was_concave)
	{
		LOG_WARN("%s: polygon is concave or self-crossing; using its convex hull (%d vertices).\n", label, result.count);
	}
	*out_shape = result;
	return true;
}

// Map stable prefab role names to the engine's composable role bits.
bool ReadEntityRoles(const cJSON *array, EntityRoleFlags *out_roles)
{
	if (!cJSON_IsArray(array) || !out_roles)
	{
		return false;
	}

	EntityRoleFlags roles = ENTITY_ROLE_NONE;
	int role_count = cJSON_GetArraySize(array);
	for (int role_index = 0; role_index < role_count; role_index++)
	{
		const char *role_name = cJSON_GetStringValue(cJSON_GetArrayItem(array, role_index));
		EntityRoleFlags role_bit = ENTITY_ROLE_NONE;
		if (!role_name || !EntityRoleFromName(role_name, &role_bit))
		{
			return false;
		}
		roles |= role_bit;
	}

	*out_roles = roles;
	return true;
}

// Read a non-negative integral cooldown value from the portal component.
static bool ReadPrefabCooldown(const cJSON *portal, int *out_cooldown_frames)
{
	const cJSON *value = cJSON_GetObjectItemCaseSensitive(portal, "cooldown_frames");
	if (!cJSON_IsNumber(value) || !out_cooldown_frames ||
		!isfinite(value->valuedouble) || value->valuedouble < 0.0 ||
		value->valuedouble > INT_MAX)
	{
		return false;
	}

	int cooldown_frames = (int)value->valuedouble;
	if ((double)cooldown_frames != value->valuedouble)
	{
		return false;
	}

	*out_cooldown_frames = cooldown_frames;
	return true;
}

// Read a positive integral member (e.g. tooth_count, vertice_count) from a JSON object.
static bool ReadPrefabPositiveInt(const cJSON *object, const char *name, int *out_value)
{
	const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
	if (!cJSON_IsNumber(value) || !out_value ||
		!isfinite(value->valuedouble) || value->valuedouble < 1.0 ||
		value->valuedouble > INT_MAX)
	{
		return false;
	}

	int as_int = (int)value->valuedouble;
	// Reject non-integral values (e.g. 8.5) so counts stay whole.
	if ((double)as_int != value->valuedouble)
	{
		return false;
	}

	*out_value = as_int;
	return true;
}

// Parse physics parameters.
static bool ParsePhysicsComponent(const cJSON *physics, Body2dParams *out_physics)
{
	if (!cJSON_IsObject(physics) || !out_physics)
	{
		return false;
	}

	Body2dParams result = {0};
	result.shape_type = SHAPE_AUTO;
	// Default to a 4-vertex box: with SHAPE_AUTO, a vertice_count of 4 resolves to SHAPE_SQUARE
	// (a proper width x height rectangle), which is a far less surprising baseline collider for a
	// plain prefab than the old smooth 64-gon circle. Component prefabs (gear/rotor/portal) override
	// this anyway (gear derives it from tooth_count; portal/rotor build their own geometry), so this
	// default only affects plain physics prefabs that omit vertice_count.
	result.vertice_count = 4;
	result.anchor_position = ZERO_VECTOR_2D;

	// Optional authored polygon: replaces width/height (which become derived from its bounds). Absent keeps the box path.
	const cJSON *shape = cJSON_GetObjectItemCaseSensitive(physics, "shape");
	if (shape)
	{
		if (!ParsePrefabPolygon(shape, "Prefab physics", &result.hitbox))
		{
			return false;
		}
		const Vector2d size = PolygonShape_Size(&result.hitbox);
		result.width = size.x;
		result.height = size.y;
		result.shape_type = SHAPE_POLYGON;
		// Optional authored collider pieces beside the vertices (absent = fitted from the outline). They are written in the
		// same frame as the vertices, which Polygon_BuildHitbox re-centred, so shift them by the same amount.
		const cJSON *pieces = cJSON_GetObjectItemCaseSensitive(shape, "pieces");
		if (pieces)
		{
			if (!Collider2dJson_Parse(pieces, &result.collider))
			{
				LOG_WARN("Prefab physics: 'pieces' is not a valid collider piece list.\n");
				return false;
			}
			Collider2d_Translate(&result.collider,
								 (Vector2d){-result.hitbox.centroid_shift.x, -result.hitbox.centroid_shift.y});
			result.has_collider = true;
		}
	}
	else if (!ReadPrefabFloatMember(physics, "width", 0.0, FLT_MAX, &result.width) ||
			 !ReadPrefabFloatMember(physics, "height", 0.0, FLT_MAX, &result.height) ||
			 result.width <= 0.0f || result.height <= 0.0f)
	{
		return false;
	}
	if (!ReadPrefabFloatMember(physics, "mass", 0.0, FLT_MAX, &result.mass) ||
		!ReadPrefabFloatMember(physics, "restitution", 0.0, 1.0, &result.restitution) ||
		!ReadPrefabFloatMember(physics, "friction", 0.0, FLT_MAX, &result.friction) ||
		!ReadPrefabVector2(physics, "velocity", &result.velocity) ||
		!ReadPrefabVector2(physics, "acceleration", &result.acceleration))
	{
		return false;
	}

	// Optional vertice_count: shape builders (e.g. gear/rotor) read this as their primitive
	// facet/tooth count. Absent keeps the default (4, a box/SHAPE_SQUARE); when present it must be
	// a positive integer within the vertex budget (e.g. 3 = triangle, or a higher count for a
	// smooth polygon up to MAX_SHAPE_VERTICES).
	if (cJSON_GetObjectItemCaseSensitive(physics, "vertice_count"))
	{
		if (!ReadPrefabPositiveInt(physics, "vertice_count", &result.vertice_count) ||
			result.vertice_count > MAX_SHAPE_VERTICES)
		{
			return false;
		}
	}

	// Optional gravity_scale: how strongly both gravities pull the body (1 = normal, 0 = none, negative = reversed).
	if (cJSON_GetObjectItemCaseSensitive(physics, "gravity_scale"))
	{
		if (!ReadPrefabFloatMember(physics, "gravity_scale", -100.0, 100.0, &result.gravity_scale))
		{
			return false;
		}
		result.has_gravity_scale = true;
	}

	*out_physics = result;
	return true;
}

// Parse portal component from prefab JSON. Seeds the historic physics-flag policy
// (lock_position=true) explicitly so the create path keeps today's locked portal;
// the prefab JSON schema is unchanged (no new keys read here).
static bool ParsePortalComponent(const cJSON *portal, PortalComponentParams *out_params)
{
	if (!cJSON_IsObject(portal) || !out_params)
	{
		return false;
	}

	PortalComponentParams result = {0};
	if (!ReadEntityRoles(cJSON_GetObjectItemCaseSensitive(portal, "entrant_roles"),
						 &result.entrant_roles) || !ReadPrefabCooldown(portal, &result.cooldown_frames))
	{
		return false;
	}

	// Historic default: a created portal is position-locked. Set explicitly because C
	// zero-initialises omitted fields to false.
	result.lock_position = true;

	*out_params = result;
	return true;
}

// Parse rotor component from prefab JSON. The rotor has no authored behaviour data, so this only
// seeds the historic physics-flag policy (lock_position=true) explicitly so the create path keeps
// today's locked rotor. What keeps it turning is a motor (a "motor" block, or the default one
// ResolvePrefabMotor gives a rotor prefab that has none).
static bool ParseRotorComponent(const cJSON *rotor, RotorComponentParams *out_params)
{
	if (!cJSON_IsObject(rotor) || !out_params)
	{
		return false;
	}

	// Historic defaults applied explicitly (C zero-inits omitted fields to false).
	*out_params = (RotorComponentParams){
		.lock_position = true};
	return true;
}

// Parse gear component from prefab JSON. The gear carries its meshing identity (teeth, module);
// runtime engagement state is derived in GearComponent_Initialise. Also seeds the historic
// physics-flag policy (lock_position=true) explicitly so the create path keeps today's locked
// gear. The old driver keys (is_driver, drive_angular_velocity) are not read here: they are
// converted to a motor by ResolvePrefabMotor.
static bool ParseGearComponent(const cJSON *gear, GearComponentParams *out_params)
{
	if (!cJSON_IsObject(gear) || !out_params)
	{
		return false;
	}

	GearComponentParams result = {0};

	// Historic default applied explicitly (C zero-inits omitted fields to false).
	result.lock_position = true;

	// Required: positive tooth count and positive module (both needed to form gear ratios).
	if (!ReadPrefabPositiveInt(gear, "tooth_count", &result.tooth_count) ||
		!ReadPrefabFloatMember(gear, "module", 0.0, FLT_MAX, &result.module) ||
		result.module <= 0.0f)
	{
		return false;
	}

	*out_params = result;
	return true;
}

// Parse a prefab "motor" block: optional "speed" (target angular velocity, rad/s, default
// MOTOR_DEFAULT_SPEED) and optional "max_torque" (N m, default MOTOR_DEFAULT_MAX_TORQUE). A wrong
// type or a value MotorComponent_Initialise refuses invalidates the block.
static bool ParseMotorComponent(const cJSON *motor, MotorComponentParams *out_params)
{
	if (!cJSON_IsObject(motor) || !out_params)
	{
		return false;
	}

	MotorComponentParams result = MotorComponent_DefaultParams();
	if ((cJSON_GetObjectItemCaseSensitive(motor, "speed") &&
		 !ReadPrefabFloatMember(motor, "speed", -MOTOR_MAX_SPEED, MOTOR_MAX_SPEED, &result.speed)) ||
		(cJSON_GetObjectItemCaseSensitive(motor, "max_torque") &&
		 !ReadPrefabFloatMember(motor, "max_torque", 0.0, MOTOR_MAX_TORQUE, &result.max_torque)))
	{
		return false;
	}

	// Validate through the component's own rules, so the prefab and the scene cannot disagree.
	MotorComponent probe;
	if (!MotorComponent_Initialise(&probe, &result))
	{
		return false;
	}

	*out_params = result;
	return true;
}

// Decide the motor a prefab gets, so a prefab written before motors existed behaves as it did:
//  - an explicit "motor" block is read as written;
//  - an old gear's is_driver true becomes a motor at its drive_angular_velocity (the historic
//    2 rad/s spin when that is 0), with the default torque limit. The old keys are deprecated, so
//    a warning names the replacement; a gear that was not a driver gets no motor;
//  - a rotor with no motor block gets the default motor, as a rotor used to spin by default.
// Sets *out_has_motor and fills *out_params when a motor is wanted. False when a "motor" block or an
// old gear key is invalid (the prefab is rejected).
static bool ResolvePrefabMotor(const cJSON *components, const char *prefab_id, bool has_rotor, bool has_gear,
							   MotorComponentParams *out_params, bool *out_has_motor)
{
	*out_has_motor = false;

	// An explicit motor block wins over everything else.
	const cJSON *motor = cJSON_GetObjectItemCaseSensitive(components, "motor");
	if (motor)
	{
		if (!ParseMotorComponent(motor, out_params))
		{
			LOG_WARN("Prefab '%s': invalid motor block; prefab rejected.\n", prefab_id);
			return false;
		}
		*out_has_motor = true;
		return true;
	}

	// Old gear driver keys: convert, with a warning that names the replacement.
	const cJSON *gear = cJSON_GetObjectItemCaseSensitive(components, "gear");
	if (has_gear && (cJSON_GetObjectItemCaseSensitive(gear, "is_driver") ||
					 cJSON_GetObjectItemCaseSensitive(gear, "drive_angular_velocity")))
	{
		LOG_WARN("Prefab '%s': gear keys is_driver / drive_angular_velocity are deprecated; read as a motor "
				 "(use a \"motor\" block with speed and max_torque).\n", prefab_id);
		const cJSON *is_driver = cJSON_GetObjectItemCaseSensitive(gear, "is_driver");
		float drive = 0.0f;
		if (cJSON_GetObjectItemCaseSensitive(gear, "drive_angular_velocity") &&
			!ReadPrefabFloatMember(gear, "drive_angular_velocity", -FLT_MAX, FLT_MAX, &drive))
		{
			return false;
		}
		if (cJSON_IsTrue(is_driver))
		{
			*out_params = MotorComponent_DefaultParams();
			if (drive != 0.0f)
			{
				out_params->speed = drive;
			}
			// The old value must still be one a motor accepts (a speed beyond MOTOR_MAX_SPEED rejects the prefab).
			MotorComponent probe;
			*out_has_motor = MotorComponent_Initialise(&probe, out_params);
			return *out_has_motor;
		}
		return true; // Not a driver: meshing drives it, as before
	}

	// A rotor with no motor block spins by default, as it always did.
	if (has_rotor)
	{
		*out_params = MotorComponent_DefaultParams();
		*out_has_motor = true;
	}
	return true;
}

// Parse health configuration from prefab JSON.
static bool ParseHealthComponent(const cJSON *health, HealthComponentParams *out_params)
{
	if (!cJSON_IsObject(health) || !out_params)
	{
		return false;
	}

	HealthComponentParams result = {0};
	if (!ReadPrefabFloatMember(health, "max_health", 0.0, FLT_MAX, &result.max_health) ||
		result.max_health <= 0.0f)
	{
		return false;
	}

	*out_params = result;
	return true;
}

// Parse a "sprite" block (shared with the projectile templates through prefab_json.h). Reads a
// required non-empty "texture_path" string, a positive two-element "size" array, an optional
// two-element "offset" array (default {0,0}), an optional four-element RGBA "tint" array
// (0-255 ints, default white) and an optional boolean "upright" (default false). "size" is required when default_size is NULL; otherwise an absent
// "size" takes *default_size (a present but malformed size is still an error). The path is copied
// into the inline buffer so the resulting params retain no pointer into the parsed cJSON document
// (which is freed before the catalogue uses them).
bool ParsePrefabSprite(const cJSON *sprite, const Vector2d *default_size, SpriteComponentParams *out_params)
{
	if (!cJSON_IsObject(sprite) || !out_params)
	{
		return false;
	}

	SpriteComponentParams result = {0};

	// texture_path: required, non-empty string. Copy inline (snprintf truncates safely).
	const cJSON *texture_path = cJSON_GetObjectItemCaseSensitive(sprite, "texture_path");
	const char *path_text = cJSON_GetStringValue(texture_path);
	if (!path_text || path_text[0] == '\0')
	{
		return false;
	}
	snprintf(result.texture_path, sizeof result.texture_path, "%s", path_text);

	// size: two-element array, both components strictly positive. Absent is allowed only when the
	// caller supplied a default.
	if (default_size && !cJSON_GetObjectItemCaseSensitive(sprite, "size"))
	{
		result.size = *default_size;
	}
	else if (!ReadPrefabVector2(sprite, "size", &result.size))
	{
		return false;
	}
	if (result.size.x <= 0.0f || result.size.y <= 0.0f)
	{
		return false;
	}

	// offset: optional; default centred on the anchor. A present-but-malformed offset is an error.
	const cJSON *offset = cJSON_GetObjectItemCaseSensitive(sprite, "offset");
	if (offset)
	{
		if (!ReadPrefabVector2(sprite, "offset", &result.offset))
		{
			return false;
		}
	}
	else
	{
		result.offset = (Vector2d){0.0f, 0.0f};
	}

	// tint: optional; default opaque white. A present-but-malformed tint is an error.
	const cJSON *tint = cJSON_GetObjectItemCaseSensitive(sprite, "tint");
	if (tint)
	{
		if (!cJSON_IsArray(tint) || cJSON_GetArraySize(tint) != 4)
		{
			return false;
		}
		float channels[4] = {0.0f, 0.0f, 0.0f, 0.0f};
		for (int c = 0; c < 4; c++)
		{
			if (!ReadPrefabFloat(cJSON_GetArrayItem(tint, c), 0.0, 255.0, &channels[c]))
			{
				return false;
			}
		}
		result.tint = (ColourRgba){
			.r = (unsigned char)channels[0],
			.g = (unsigned char)channels[1],
			.b = (unsigned char)channels[2],
			.a = (unsigned char)channels[3]};
	}
	else
	{
		result.tint = (ColourRgba){.r = 255, .g = 255, .b = 255, .a = 255};
	}

	// upright: optional boolean, default false (flat on the ground). Present-but-not-a-boolean is an error.
	const cJSON *upright = cJSON_GetObjectItemCaseSensitive(sprite, "upright");
	if (upright)
	{
		if (!cJSON_IsBool(upright))
		{
			return false;
		}
		result.upright = cJSON_IsTrue(upright);
	}

	*out_params = result;
	return true;
}

// Read an optional colour member into *out: a four-element RGBA array (0-255 each), or a palette name or "#RRGGBB[AA]"
// string. Absent leaves *out unchanged; present but malformed returns false.
static bool ReadPrefabTint(const cJSON *object, const char *name, ColourRgba *out)
{
	const cJSON *tint = cJSON_GetObjectItemCaseSensitive(object, name);
	if (!tint)
	{
		return true;
	}
	if (cJSON_IsString(tint))
	{
		return Colour_ParseText(tint->valuestring, out); // A palette name or "#RRGGBB[AA]"
	}
	if (!cJSON_IsArray(tint) || cJSON_GetArraySize(tint) != 4)
	{
		return false;
	}
	float channels[4] = {0.0f, 0.0f, 0.0f, 0.0f};
	for (int c = 0; c < 4; c++)
	{
		if (!ReadPrefabFloat(cJSON_GetArrayItem(tint, c), 0.0, 255.0, &channels[c]))
		{
			return false;
		}
	}
	*out = (ColourRgba){(unsigned char)channels[0], (unsigned char)channels[1], (unsigned char)channels[2],
						(unsigned char)channels[3]};
	return true;
}

// Read an optional positive "tile_size" member into *out (left unchanged when absent). False when present but invalid.
static bool ReadPrefabTileSize(const cJSON *object, float *out)
{
	if (!cJSON_GetObjectItemCaseSensitive(object, "tile_size"))
	{
		return true;
	}
	return ReadPrefabFloatMember(object, "tile_size", 0.0, 1000.0, out) && *out > 0.0f;
}

// Copy a "texture_path" string member into an inline buffer (left unchanged when absent). False when present but not a
// string, or too long for the buffer.
static bool ReadPrefabTexturePath(const cJSON *object, char *out, size_t out_bytes)
{
	const cJSON *texture_path = cJSON_GetObjectItemCaseSensitive(object, "texture_path");
	if (!texture_path)
	{
		return true;
	}
	const char *path_text = cJSON_GetStringValue(texture_path);
	if (!path_text || strlen(path_text) >= out_bytes)
	{
		return false;
	}
	snprintf(out, out_bytes, "%s", path_text);
	return true;
}

// Parse one textures slot object. Every key is optional: "texture_path" (string), "mapping" ("stretch" / "tile" /
// "wrap"), "tile_size" (positive), "tint" and "colour" (RGBA array, palette name or hex; colour absent = none), "top" and "all_walls" (booleans, default true) and "walls" (an array
// of wall numbers 0 to 63). Any present key of the wrong type or range is an error. Only reads JSON.
static bool ParsePrefabTexturesSlot(const cJSON *slot_json, TexturesSlotParams *out)
{
	if (!cJSON_IsObject(slot_json))
	{
		return false;
	}
	TexturesSlotParams slot = TexturesSlot_DefaultParams();
	const cJSON *mapping = cJSON_GetObjectItemCaseSensitive(slot_json, "mapping");
	if (!ReadPrefabTexturePath(slot_json, slot.texture_path, sizeof slot.texture_path) ||
		(mapping && !TexturesMapping_FromName(cJSON_GetStringValue(mapping), &slot.mapping)) ||
		!ReadPrefabTileSize(slot_json, &slot.tile_size) || !ReadPrefabTint(slot_json, "tint", &slot.tint) ||
		!ReadPrefabTint(slot_json, "colour", &slot.colour))
	{
		return false;
	}

	// Coverage flags: TOP and ALL WALLS default on, so a slot with no coverage keys textures everything.
	static const struct
	{
		const char *key;
		uint8_t flag;
	} s_cover_keys[] = {{"top", TEXTURES_COVERS_TOP}, {"all_walls", TEXTURES_COVERS_ALL_WALLS}};
	for (size_t i = 0; i < sizeof s_cover_keys / sizeof s_cover_keys[0]; i++)
	{
		const cJSON *flag = cJSON_GetObjectItemCaseSensitive(slot_json, s_cover_keys[i].key);
		if (!flag)
		{
			continue;
		}
		if (!cJSON_IsBool(flag))
		{
			return false;
		}
		slot.covers = cJSON_IsTrue(flag) ? (uint8_t)(slot.covers | s_cover_keys[i].flag)
										 : (uint8_t)(slot.covers & (uint8_t)~s_cover_keys[i].flag);
	}

	// Specific walls: whole numbers 0 .. 63, one bit each.
	const cJSON *walls = cJSON_GetObjectItemCaseSensitive(slot_json, "walls");
	if (walls && !cJSON_IsArray(walls))
	{
		return false;
	}
	const cJSON *wall = NULL;
	cJSON_ArrayForEach(wall, walls)
	{
		float number = 0.0f;
		if (!ReadPrefabFloat(wall, 0.0, 63.0, &number) || number != floorf(number))
		{
			return false;
		}
		slot.walls |= (uint64_t)1u << (int)number;
	}

	*out = slot;
	return true;
}

// Parse a "textures" block (an older prefab calls it "material"): { "slots": [ slot, ... ] } with at most TEXTURES_MAX_SLOTS slots (see
// ParsePrefabTexturesSlot). Only reads JSON: the textures are loaded when the entity is created.
static bool ParsePrefabTextures(const cJSON *textures, TexturesComponentParams *out)
{
	if (!cJSON_IsObject(textures))
	{
		return false;
	}
	const cJSON *slots = cJSON_GetObjectItemCaseSensitive(textures, "slots");
	if (slots && (!cJSON_IsArray(slots) || cJSON_GetArraySize(slots) > TEXTURES_MAX_SLOTS))
	{
		return false;
	}
	TexturesComponentParams params = {0};
	const cJSON *slot = NULL;
	cJSON_ArrayForEach(slot, slots)
	{
		if (!ParsePrefabTexturesSlot(slot, &params.slots[params.slot_count]))
		{
			return false;
		}
		params.slot_count++;
	}
	*out = params;
	return true;
}

// A sprite block written while sprites had a FILL mode ("mode": "fill") describes a texture mapped onto the polygon,
// which is now a TEXTURES component. Convert it to one slot covering TOP and ALL WALLS with the sprite's texture, tint, mapping
// and tile size. Returns false for a malformed block.
static bool ConvertPrefabFillSprite(const cJSON *sprite, TexturesComponentParams *out)
{
	TexturesSlotParams slot = TexturesSlot_DefaultParams();
	const cJSON *mapping = cJSON_GetObjectItemCaseSensitive(sprite, "mapping");
	if (!ReadPrefabTexturePath(sprite, slot.texture_path, sizeof slot.texture_path) ||
		(mapping && !TexturesMapping_FromName(cJSON_GetStringValue(mapping), &slot.mapping)) ||
		!ReadPrefabTileSize(sprite, &slot.tile_size) || !ReadPrefabTint(sprite, "tint", &slot.tint))
	{
		return false;
	}
	*out = (TexturesComponentParams){.slot_count = 1};
	out->slots[0] = slot;
	return true;
}

// Parse an "extrusion" block: a required positive "height", and optional "profile" ("box" / "taper" / "dome" /
// "sphere", default box), "top_scale" (0 to 1, the taper's top size, default 0.5) and "segments" (a whole number of
// bands for a dome or sphere, 2 to 12, default 6). Any present key of the wrong type or range is an error.
static bool ParsePrefabExtrusion(const cJSON *extrusion, ExtrusionComponentParams *out)
{
	ExtrusionComponentParams params = {.top_scale = EXTRUSION_DEFAULT_TOP_SCALE,
	                                   .profile = EXTRUSION_PROFILE_BOX,
	                                   .segments = EXTRUSION_DEFAULT_SEGMENTS};
	if (!cJSON_IsObject(extrusion) || !ReadPrefabFloatMember(extrusion, "height", 0.0, FLT_MAX, &params.height) ||
		params.height <= 0.0f)
	{
		return false;
	}
	const cJSON *profile = cJSON_GetObjectItemCaseSensitive(extrusion, "profile");
	if (profile && !ExtrusionProfile_FromName(cJSON_GetStringValue(profile), &params.profile))
	{
		return false;
	}
	if (cJSON_GetObjectItemCaseSensitive(extrusion, "top_scale") &&
		!ReadPrefabFloatMember(extrusion, "top_scale", 0.0, 1.0, &params.top_scale))
	{
		return false;
	}
	if (cJSON_GetObjectItemCaseSensitive(extrusion, "segments"))
	{
		float segments = 0.0f;
		if (!ReadPrefabFloatMember(extrusion, "segments", EXTRUSION_MIN_SEGMENTS, EXTRUSION_MAX_SEGMENTS, &segments) ||
			segments != floorf(segments))
		{
			return false;
		}
		params.segments = (int)segments;
	}
	*out = params;
	return true;
}

// Copy a string into a lower-case buffer so names can be matched case-insensitively with strcmp.
// Returns false when the source does not fit (so an over-long name is treated as unknown).
bool CopyLowercase(const char *source, char *out_buffer, size_t buffer_size)
{
	if (!source || !out_buffer || strlen(source) >= buffer_size)
	{
		return false;
	}

	size_t index = 0;
	for (; source[index] != '\0'; index++)
	{
		out_buffer[index] = (char)tolower((unsigned char)source[index]);
	}
	out_buffer[index] = '\0';
	return true;
}

// Parse the optional "launcher" block from prefab JSON. Every key is optional and defaults come
// from LauncherComponent_DefaultParams (the same source COMP ADD uses). An unknown aim_mode or
// projectile name warns and keeps the default; an out-of-range recoil_factor warns and is clamped;
// a non-finite or non-positive muzzle_energy warns and keeps the default;
// target_id is runtime-only so it warns and is ignored. Returns false (the caller logs and skips
// the component) when a value has the wrong type or the final launcher is invalid.
static bool ParseLauncherComponent(const cJSON *launcher, LauncherComponentParams *out_params)
{
	if (!cJSON_IsObject(launcher) || !out_params)
	{
		return false;
	}

	LauncherComponentParams result = LauncherComponent_DefaultParams();
	char name_buffer[PREFAB_NAME_BUFFER_SIZE];

	// aim_mode: "local" | "cursor" | "target", case-insensitive.
	const cJSON *aim_mode = cJSON_GetObjectItemCaseSensitive(launcher, "aim_mode");
	if (aim_mode)
	{
		// name_buffer is only read when the copy succeeded (short-circuit), so it is never uninitialised.
		const bool has_name = cJSON_IsString(aim_mode) &&
							  CopyLowercase(aim_mode->valuestring, name_buffer, sizeof name_buffer);
		if (!has_name || !LauncherAimMode_FromName(name_buffer, &result.aim_mode))
		{
			LOG_WARN("Prefab launcher: unknown aim_mode; using LOCAL.\n");
		}
	}
	// fire_mode: "single" (the default) | "automatic", case-insensitive.
	const cJSON *fire_mode = cJSON_GetObjectItemCaseSensitive(launcher, "fire_mode");
	if (fire_mode)
	{
		const bool has_name = cJSON_IsString(fire_mode) &&
							  CopyLowercase(fire_mode->valuestring, name_buffer, sizeof name_buffer);
		if (!has_name || !LauncherFireMode_FromName(name_buffer, &result.fire_mode))
		{
			LOG_WARN("Prefab launcher: unknown fire_mode; using single.\n");
		}
	}

	// muzzle_offset: optional [x, y, z] in the shooter's own axes (default [0, 0, 0]); a malformed one is an error.
	const cJSON *muzzle_offset = cJSON_GetObjectItemCaseSensitive(launcher, "muzzle_offset");
	if (muzzle_offset)
	{
		const cJSON *x = cJSON_GetArrayItem(muzzle_offset, 0);
		const cJSON *y = cJSON_GetArrayItem(muzzle_offset, 1);
		const cJSON *z = cJSON_GetArrayItem(muzzle_offset, 2);
		if (!cJSON_IsArray(muzzle_offset) || cJSON_GetArraySize(muzzle_offset) != 3 || !cJSON_IsNumber(x) ||
			!cJSON_IsNumber(y) || !cJSON_IsNumber(z))
		{
			LOG_WARN("Prefab launcher: muzzle_offset must be three numbers.\n");
			return false;
		}
		result.muzzle_offset = (Vector3d){(float)x->valuedouble, (float)y->valuedouble, (float)z->valuedouble};
	}
	// aim_angle (radians) and cooldown (seconds): optional numbers; a wrong type invalidates the block.
	if (cJSON_GetObjectItemCaseSensitive(launcher, "aim_angle") &&
		!ReadPrefabFloatMember(launcher, "aim_angle", -FLT_MAX, FLT_MAX, &result.aim_angle))
	{
		return false;
	}
	if (cJSON_GetObjectItemCaseSensitive(launcher, "cooldown") &&
		!ReadPrefabFloatMember(launcher, "cooldown", 0.0, FLT_MAX, &result.cooldown))
	{
		return false;
	}

	// muzzle_distance: <= 0 means automatic, so a negative authored value is normalised to 0.
	if (cJSON_GetObjectItemCaseSensitive(launcher, "muzzle_distance"))
	{
		if (!ReadPrefabFloatMember(launcher, "muzzle_distance", -FLT_MAX, FLT_MAX, &result.muzzle_distance))
		{
			return false;
		}
		if (result.muzzle_distance < 0.0f)
		{
			result.muzzle_distance = 0.0f;
		}
	}

	// projectile: template name resolved through the table loaded at start-up from projectiles/*.json
	// (Projectile_InitTemplates runs before the prefab catalogue so these names resolve).
	const cJSON *projectile = cJSON_GetObjectItemCaseSensitive(launcher, "projectile");
	if (projectile)
	{
		if (!cJSON_IsString(projectile) || !CopyLowercase(projectile->valuestring, name_buffer, sizeof name_buffer) ||
			!Projectile_TypeFromName(name_buffer, &result.projectile_type))
		{
			LOG_WARN("Prefab launcher: unknown projectile name; using BOLT.\n");
			result.projectile_type = PROJECTILE_TEMPLATE_BOLT;
		}
	}

	// recoil_factor: clamp to [0, 1] with a warning.
	if (cJSON_GetObjectItemCaseSensitive(launcher, "recoil_factor"))
	{
		if (!ReadPrefabFloatMember(launcher, "recoil_factor", -FLT_MAX, FLT_MAX, &result.recoil_factor))
		{
			return false;
		}
		if (result.recoil_factor < 0.0f || result.recoil_factor > 1.0f)
		{
			LOG_WARN("Prefab launcher: recoil_factor %.2f is outside [0, 1]; clamping.\n", result.recoil_factor);
			result.recoil_factor = result.recoil_factor < 0.0f ? 0.0f : 1.0f;
		}
	}

	// muzzle_energy (joules): a non-number invalidates the block; a non-finite, non-positive or
	// float-overflowing number warns and keeps the default (launch speed is sqrt(2E / m), so E must be > 0).
	const cJSON *muzzle_energy = cJSON_GetObjectItemCaseSensitive(launcher, "muzzle_energy");
	if (muzzle_energy)
	{
		if (!cJSON_IsNumber(muzzle_energy))
		{
			return false;
		}
		if (!isfinite(muzzle_energy->valuedouble) || muzzle_energy->valuedouble <= 0.0 ||
			muzzle_energy->valuedouble > FLT_MAX)
		{
			LOG_WARN("Prefab launcher: muzzle_energy must be finite and > 0; using the default.\n");
		}
		else
		{
			result.muzzle_energy = (float)muzzle_energy->valuedouble;
		}
	}
	// elevation_degrees: optional launch angle above the ground plane (0 = flat, the default; 45 = a mortar arc).
	if (cJSON_GetObjectItemCaseSensitive(launcher, "elevation_degrees"))
	{
		float elevation_degrees = 0.0f;
		if (!ReadPrefabFloatMember(launcher, "elevation_degrees", 0.0, 85.0, &elevation_degrees))
		{
			return false;
		}
		result.elevation = elevation_degrees * RADIANS_PER_DEGREE;
	}

	// target_id is a runtime entity id and cannot be authored.
	if (cJSON_GetObjectItemCaseSensitive(launcher, "target_id"))
	{
		LOG_WARN("Prefab launcher: target_id is runtime-only and is ignored.\n");
	}

	// Validate the assembled launcher (mode, template, finite and non-negative values).
	LauncherComponent candidate = {0};
	if (!LauncherComponent_Initialise(&candidate, &result))
	{
		return false;
	}

	*out_params = result;
	return true;
}

// Read the optional boolean members "visible" and "selectable" of `object`. A member set to false adds the
// matching bit to *out_status_clear (the flags to CLEAR on the new entity); true or absent changes nothing, as
// both flags are on by default. A present member that is not a boolean returns false.
bool ReadEntityPresentation(const cJSON *object, EntityStatusFlags *out_status_clear)
{
	if (!cJSON_IsObject(object) || !out_status_clear)
	{
		return false;
	}

	static const struct
	{
		const char *key;
		EntityStatusFlags bit;
	} members[] = {
		{"visible", ENTITY_STATUS_FLAG_VISIBLE},
		{"selectable", ENTITY_STATUS_FLAG_SELECTABLE}};
	for (size_t i = 0; i < sizeof members / sizeof members[0]; i++)
	{
		const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, members[i].key);
		if (!value)
		{
			continue;
		}
		if (!cJSON_IsBool(value))
		{
			return false;
		}
		if (cJSON_IsFalse(value))
		{
			*out_status_clear = (EntityStatusFlags)(*out_status_clear | members[i].bit);
		}
	}
	return true;
}

// Parse an array of lower-case flag names through a table into a bit mask. An unknown name or a non-string
// entry fails the whole read (a prefab with a typo in its flags is rejected, like any other malformed block).
static bool ReadFlagNameArray(const cJSON *array, const FlagName *names, size_t name_count,
							  const char *label, int *out_flags)
{
	if (!cJSON_IsArray(array))
	{
		return false;
	}

	int flags = 0;
	const cJSON *entry = NULL;
	cJSON_ArrayForEach(entry, array)
	{
		char lower[32];
		int bit = 0;
		if (!cJSON_IsString(entry) || !CopyLowercase(entry->valuestring, lower, sizeof lower) ||
			!FlagNames_Find(names, name_count, lower, &bit))
		{
			LOG_WARN("Prefab flags: unknown %s name.\n", label);
			return false;
		}
		flags |= bit;
	}
	*out_flags = flags;
	return true;
}

// Parse the optional top-level "flags" block into the entity metadata overrides:
//   "roles"        replaces the default role set ("body")             - array of role names
//   "collides_with" replaces the default collision mask                    - array of role names
//   "capabilities"  added to the entity's capabilities                     - damageable, sensor, ...
//   "constraints"   added to the entity's constraints                      - pinned, static, ...
//   "visible" / "selectable"  false clears that status flag (default on)  - booleans
// Every key is optional. Returns false when a present key is malformed.
static bool ParsePrefabFlags(const cJSON *flags, EntityMetadataParams *out_metadata)
{
	if (!cJSON_IsObject(flags) || !out_metadata)
	{
		return false;
	}

	EntityMetadataParams result = {0};

	const cJSON *roles = cJSON_GetObjectItemCaseSensitive(flags, "roles");
	if (roles)
	{
		if (!ReadEntityRoles(roles, &result.roles))
		{
			return false;
		}
		result.override_roles = true;
	}

	const cJSON *collides_with = cJSON_GetObjectItemCaseSensitive(flags, "collides_with");
	if (collides_with)
	{
		if (!ReadEntityRoles(collides_with, &result.collision_role_mask))
		{
			return false;
		}
		result.override_collision_mask = true;
	}

	int bits = 0;
	const cJSON *capabilities = cJSON_GetObjectItemCaseSensitive(flags, "capabilities");
	if (capabilities)
	{
		if (!ReadFlagNameArray(capabilities, g_entity_capability_names, g_entity_capability_name_count,
							   "capability", &bits))
		{
			return false;
		}
		result.capabilities = (EntityCapabilityFlags)bits;
	}

	const cJSON *constraints = cJSON_GetObjectItemCaseSensitive(flags, "constraints");
	if (constraints)
	{
		if (!ReadFlagNameArray(constraints, g_entity_constraint_names, g_entity_constraint_name_count,
							   "constraint", &bits))
		{
			return false;
		}
		result.constraints = (EntityConstraintFlags)bits;
	}

	if (!ReadEntityPresentation(flags, &result.status_clear))
	{
		return false;
	}

	*out_metadata = result;
	return true;
}

// Decode a generic prefab into entity creation parameters by dispatching component parsers.
static bool DecodePrefab(const cJSON *root, EntityCreateParams *out_params)
{
	if (!cJSON_IsObject(root) || !out_params)
	{
		return false;
	}

    // Resolve all top-level fields.
	const cJSON *schema_version = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
	const cJSON *prefab_id = cJSON_GetObjectItemCaseSensitive(root, "prefab_id");
	const cJSON *components = cJSON_GetObjectItemCaseSensitive(root, "components");

	// Validate schema and top-level fields.
	if (!cJSON_IsNumber(schema_version) || schema_version->valuedouble != 1.0 ||
		!cJSON_IsString(prefab_id) || !prefab_id->valuestring ||
		prefab_id->valuestring[0] == '\0' || !cJSON_IsObject(components))
	{
		return false;
	}

	const cJSON *physics = cJSON_GetObjectItemCaseSensitive(components, "physics");
	if (!cJSON_IsObject(physics))
	{
		return false;
	}

	EntityCreateParams params = {0};

	// Optional entity-level flags (roles, collision mask, capabilities, constraints, visible, selectable).
	const cJSON *flags = cJSON_GetObjectItemCaseSensitive(root, "flags");
	if (flags && !ParsePrefabFlags(flags, &params.metadata))
	{
		LOG_WARN("Prefab '%s': invalid \"flags\" block; prefab rejected.\n", prefab_id->valuestring);
		return false;
	}

	// Parse physics (common to all entity types).
	if (!ParsePhysicsComponent(physics, &params.physics))
	{
		return false;
	}

	// Optional top-level "line_width": the outline width in screen pixels (0 = no outline, up to
	// OUTLINE_MAX_LINE_WIDTH). Absent keeps the default hairline; any other value rejects the prefab.
	if (cJSON_GetObjectItemCaseSensitive(root, "line_width"))
	{
		if (!ReadPrefabFloatMember(root, "line_width", 0.0, OUTLINE_MAX_LINE_WIDTH, &params.physics.line_width))
		{
			LOG_WARN("Prefab '%s': line_width must be a number from 0 to %.0f; prefab rejected.\n", prefab_id->valuestring,
					 (double)OUTLINE_MAX_LINE_WIDTH);
			return false;
		}
		params.physics.has_line_width = true;
	}

	// Optional top-level "emissive": how brightly the body glows whatever the light (0 = lit as usual, 1 = its own
	// colours, up to BODY2D_MAX_EMISSIVE). Absent keeps it lit; any other value rejects the prefab.
	if (cJSON_GetObjectItemCaseSensitive(root, "emissive"))
	{
		if (!ReadPrefabFloatMember(root, "emissive", 0.0, BODY2D_MAX_EMISSIVE, &params.physics.emissive))
		{
			LOG_WARN("Prefab '%s': emissive must be a number from 0 to %.0f; prefab rejected.\n", prefab_id->valuestring,
					 (double)BODY2D_MAX_EMISSIVE);
			return false;
		}
		params.physics.has_emissive = true;
	}

	// Detect and parse portal component if present.
	const cJSON *portal = cJSON_GetObjectItemCaseSensitive(components, "portal");
	if (cJSON_IsObject(portal))
	{
		if (!ParsePortalComponent(portal, &params.portal_params))
		{
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_PORTAL;
	}

	// Detect and parse rotor component if present.
	const cJSON *rotor = cJSON_GetObjectItemCaseSensitive(components, "rotor");
	if (cJSON_IsObject(rotor))
	{
		if (!ParseRotorComponent(rotor, &params.rotor_params))
		{
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_ROTOR;
	}

	// Detect and parse gear component if present.
	const cJSON *gear = cJSON_GetObjectItemCaseSensitive(components, "gear");
	if (cJSON_IsObject(gear))
	{
		if (!ParseGearComponent(gear, &params.gear_params))
		{
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_GEAR;
	}

	// Motor: an explicit block, an old gear's driver keys, or the default a rotor always had.
	bool has_motor = false;
	if (!ResolvePrefabMotor(components, prefab_id->valuestring, (params.component_flags & CREATION_COMPONENT_ROTOR) != 0,
						   (params.component_flags & CREATION_COMPONENT_GEAR) != 0, &params.motor_params, &has_motor))
	{
		return false;
	}
	if (has_motor)
	{
		params.component_flags |= CREATION_COMPONENT_MOTOR;
	}

	// Portal, rotor and gear build their own geometry and would ignore an authored polygon, so reject the mix.
	if (params.physics.hitbox.count > 0 &&
		(params.component_flags & (CREATION_COMPONENT_PORTAL | CREATION_COMPONENT_ROTOR | CREATION_COMPONENT_GEAR)))
	{
		LOG_WARN("Prefab '%s': a polygon shape cannot be combined with portal, rotor or gear; prefab rejected.\n",
				 prefab_id->valuestring);
		return false;
	}
	// Parse health only when the prefab declares the component.
	const cJSON *health = cJSON_GetObjectItemCaseSensitive(components, "health");
	if (health)
	{
		if (!ParseHealthComponent(health, &params.health_params))
		{
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_HEALTH;
	}

	// Parse launcher only when the prefab declares it. An invalid block is logged and skipped (the
	// entity is still created, just unable to fire) rather than rejecting the whole prefab.
	const cJSON *launcher = cJSON_GetObjectItemCaseSensitive(components, "launcher");
	if (launcher)
	{
		if (ParseLauncherComponent(launcher, &params.launcher_params))
		{
			params.component_flags |= CREATION_COMPONENT_LAUNCHER;
		}
		else
		{
			LOG_WARN("Invalid launcher block in prefab; launcher skipped.\n");
		}
	}

	// Parse sprite only when the prefab declares the component.
	const cJSON *sprite = cJSON_GetObjectItemCaseSensitive(components, "sprite");
	const char *sprite_mode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sprite, "mode"));
	if (sprite && sprite_mode && strcmp(sprite_mode, "fill") == 0)
	{
		// An old FILL sprite: now a textures component (an explicit "textures" block below replaces it).
		if (!ConvertPrefabFillSprite(sprite, &params.textures_params))
		{
			LOG_WARN("Prefab '%s': invalid fill sprite; prefab rejected.\n", prefab_id->valuestring);
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_TEXTURES;
	}
	else if (sprite)
	{
		if (!ParsePrefabSprite(sprite, NULL, &params.sprite_params))
		{
			return false;
		}
		// The polygon was re-centred on its centroid, so move the sprite by the same amount to keep the art aligned.
		params.sprite_params.offset.x -= params.physics.hitbox.centroid_shift.x;
		params.sprite_params.offset.y -= params.physics.hitbox.centroid_shift.y;
		params.component_flags |= CREATION_COMPONENT_SPRITE;
	}

	// Parse a point light only when the prefab declares the component. Every key is optional and defaults to a warm
	// lamp glow. A sun is a world component, not a prefab light, so the sun keys ("heading_degrees", "elevation_degrees",
	// "strength", "ambient") or a "type" other than "point" reject the prefab.
	const cJSON *light = cJSON_GetObjectItemCaseSensitive(components, "light");
	if (light)
	{
		params.light_params = LightComponent_DefaultParams();
		bool valid = cJSON_IsObject(light);
		if (valid)
		{
			const cJSON *light_type = cJSON_GetObjectItemCaseSensitive(light, "type");
			bool sun_keys = cJSON_GetObjectItemCaseSensitive(light, "heading_degrees") ||
			                cJSON_GetObjectItemCaseSensitive(light, "elevation_degrees") ||
			                cJSON_GetObjectItemCaseSensitive(light, "strength") ||
			                cJSON_GetObjectItemCaseSensitive(light, "ambient");
			if (sun_keys || (light_type && (!cJSON_IsString(light_type) || strcmp(light_type->valuestring, "point") != 0)))
			{
				LOG_WARN("Prefab '%s': a sun is a world component, not a prefab light; prefab rejected.\n",
				         prefab_id->valuestring);
				return false;
			}
		}
		// "colour" (RGBA array, palette name or hex), "radius" (world units) and "intensity" (0 to LIGHT_INTENSITY_MAX);
		// "falloff" follows with the position keys below.
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "colour"))
		{
			valid = ReadPrefabTint(light, "colour", &params.light_params.colour);
		}
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "radius"))
		{
			valid = ReadPrefabFloatMember(light, "radius", 0.01, LIGHT_RADIUS_MAX, &params.light_params.radius);
		}
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "intensity"))
		{
			valid = ReadPrefabFloatMember(light, "intensity", 0.0, LIGHT_INTENSITY_MAX, &params.light_params.intensity);
		}
		// Where the light sits: "anchor" ("base", "middle", "top" of the entity's extrusion) and "height" (world
		// units up from it, negative down). Absent: on the ground under the entity.
		const cJSON *light_anchor = cJSON_GetObjectItemCaseSensitive(light, "anchor");
		if (valid && light_anchor)
		{
			valid = cJSON_IsString(light_anchor) &&
			        LightAnchor_FromName(light_anchor->valuestring, &params.light_params.anchor);
		}
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "height"))
		{
			valid = ReadPrefabFloatMember(light, "height", -LIGHT_HEIGHT_OFFSET_MAX, LIGHT_HEIGHT_OFFSET_MAX,
			                              &params.light_params.height_offset);
		}
		// "falloff" (0 straight-line fade to LIGHT_FALLOFF_MAX soft curve). Absent: the default of a new light.
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "falloff"))
		{
			valid = ReadPrefabFloatMember(light, "falloff", 0.0, LIGHT_FALLOFF_MAX, &params.light_params.falloff);
		}
		// A spot light's cone (all optional; without "cone_angle_degrees" the light is a point light): the cone's half-angle,
		// the share of it that fades, and where it points in the entity's own axes (heading about z, pitch above the horizontal).
		const struct
		{
			const char *key;
			double minimum;
			double maximum;
			float *out;
		} cone_keys[] = {
			{"cone_angle_degrees", 0.0, LIGHT_CONE_ANGLE_MAX * DEGREES_PER_RADIAN, &params.light_params.cone_angle},
			{"heading_degrees", -360.0, 360.0, &params.light_params.heading},
			{"pitch_degrees", -LIGHT_PITCH_MAX * DEGREES_PER_RADIAN, LIGHT_PITCH_MAX * DEGREES_PER_RADIAN, &params.light_params.pitch},
		};
		for (size_t k = 0; valid && k < sizeof cone_keys / sizeof cone_keys[0]; k++)
		{
			if (cJSON_GetObjectItemCaseSensitive(light, cone_keys[k].key))
			{
				float degrees = 0.0f;
				valid = ReadPrefabFloatMember(light, cone_keys[k].key, cone_keys[k].minimum, cone_keys[k].maximum, &degrees);
				*cone_keys[k].out = degrees * RADIANS_PER_DEGREE;
			}
		}
		if (valid && cJSON_GetObjectItemCaseSensitive(light, "cone_softness"))
		{
			valid = ReadPrefabFloatMember(light, "cone_softness", 0.0, LIGHT_CONE_SOFTNESS_MAX, &params.light_params.cone_softness);
		}		// An older prefab's "glow" (the light's own emissive core, since replaced by the body's "emissive") is ignored.
		if (!valid)
		{
			LOG_WARN("Prefab '%s': invalid light block; prefab rejected.\n", prefab_id->valuestring);
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_LIGHT;
	}

	// Parse extrusion (a visual height for a tilted camera) only when the prefab declares the component.
	const cJSON *extrusion = cJSON_GetObjectItemCaseSensitive(components, "extrusion");
	if (extrusion)
	{
		if (!ParsePrefabExtrusion(extrusion, &params.extrusion_params))
		{
			LOG_WARN("Prefab '%s': invalid extrusion (a positive \"height\" and an optional \"profile\", \"top_scale\" and \"segments\"); prefab rejected.\n",
					 prefab_id->valuestring);
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_EXTRUSION;
	}

	// Parse a textures block (texture slots for the entity's surfaces) only when the prefab declares the component.
	const cJSON *textures = cJSON_GetObjectItemCaseSensitive(components, "textures");
	if (!textures)
	{
		textures = cJSON_GetObjectItemCaseSensitive(components, "material"); // A prefab written before the rename
	}
	if (textures)
	{
		if (!ParsePrefabTextures(textures, &params.textures_params))
		{
			LOG_WARN("Prefab '%s': invalid textures block (at most %d slots); prefab rejected.\n",
					 prefab_id->valuestring, TEXTURES_MAX_SLOTS);
			return false;
		}
		params.component_flags |= CREATION_COMPONENT_TEXTURES;
	}

	*out_params = params;
	return true;
}

// Read a body prefab's top-level fields: schema 1, a non-empty prefab_id, a "body" object that validates and no
// "components" (a file is a 2D prefab or a body prefab, never both). The body item is detached from `root` into
// `*out_body`, which the caller owns (cJSON_Delete).
static bool DetachBodyPrefab(cJSON *root, cJSON **out_body)
{
	const cJSON *schema_version = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
	const cJSON *prefab_id = cJSON_GetObjectItemCaseSensitive(root, "prefab_id");
	const cJSON *body = cJSON_GetObjectItemCaseSensitive(root, "body");
	if (!cJSON_IsNumber(schema_version) || schema_version->valuedouble != 1.0 || !cJSON_IsString(prefab_id) ||
		!prefab_id->valuestring || prefab_id->valuestring[0] == '\0' || !cJSON_IsObject(body) ||
		cJSON_GetObjectItemCaseSensitive(root, "components") || !SceneBodyPrefab_Validate(body))
	{
		return false;
	}
	*out_body = cJSON_DetachItemFromObjectCaseSensitive(root, "body");
	return *out_body != NULL;
}
// Load a JSON prefab of either kind. A file with a top-level "body" object is a body prefab: its record is validated
// and handed back in `*out_body` (params zeroed). Any other file is a 2D prefab decoded into `out_params`.
// Nothing is modified on failure.
bool EntityPrefab_LoadAny(const char *file_path, EntityCreateParams *out_params, cJSON **out_body)
{
	if (!file_path || !out_params || !out_body)
	{
		return false;
	}
	char *file_text = FS_ReadFileText(file_path);
	if (!file_text)
	{
		LOG_WARN("Cannot read entity prefab: %s\n", file_path);
		return false;
	}
	cJSON *root = cJSON_Parse(file_text);
	cJSON *body = NULL;
	bool is_valid = false;
	if (cJSON_GetObjectItemCaseSensitive(root, "body"))
	{
		is_valid = DetachBodyPrefab(root, &body);
		if (is_valid)
		{
			*out_params = (EntityCreateParams){0};
			*out_body = body;
		}
	}
	else
	{
		is_valid = DecodePrefab(root, out_params);
		if (is_valid)
		{
			*out_body = NULL;
		}
	}
	if (root)
	{
		cJSON_Delete(root);
	}
	FS_FreeFileText(file_text);
	if (!is_valid)
	{
		LOG_WARN("Invalid or unsupported entity prefab: %s\n", file_path);
	}
	return is_valid;
}
// Load a 2D JSON prefab without modifying the output parameters on failure (false for a body prefab).
bool EntityPrefab_LoadFile(const char *file_path, EntityCreateParams *out_params)
{
	cJSON *body = NULL;
	if (!EntityPrefab_LoadAny(file_path, out_params, &body))
	{
		return false;
	}
	if (body)
	{
		cJSON_Delete(body); // A body prefab is not a 2D prefab
		return false;
	}
	return true;
}
