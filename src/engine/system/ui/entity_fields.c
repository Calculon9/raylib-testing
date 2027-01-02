/**********************************************************************************************
*
OBJECT FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/entity_fields.h"

#include <math.h> // isfinite
#include <string.h>
#include "colour/colour.h"            // Colour_ParseText / Colour_FormatText (the LOOK colours)
#include "common/common.h"
#include "math/helpers.h"             // DEGREES_PER_RADIAN (the rotation is shown in degrees; the entity stores radians)
#include "entities/entity_id.h"       // INVALID_ENTITY_ID
#include "system/ui/body3d_fields.h"  // Body3dFields_SelectedBody / Query / Write (a 3D body's values)
#include "system/ui/panel_shared.h"   // PanelShared_PrimaryOfKind / ResolveEntityRef
#include "ui/ui.h"                    // UI_NO_VALUE_TEXT
#include "world/target_resolver.h"    // TargetRef
#include "world/universe.h"           // Universe_FindEntity, G_Universe

// The fields, as binding keys. The first group exists for both kinds (ENTITY_FIELD_SHARED_COUNT of them, each with a
// Body3dField in s_body_keys); the rest only for a 2D body.
typedef enum EntityField
{
    ENTITY_FIELD_MASS = 0,
    ENTITY_FIELD_RESTITUTION,
    ENTITY_FIELD_FRICTION,
    ENTITY_FIELD_VEL,           // (x, y, z): z is the vertical speed (a 2D body's vz)
    ENTITY_FIELD_GRAVITY_SCALE, // How strongly gravity pulls it (1 normal, 0 none, negative reversed)
    ENTITY_FIELD_POS,           // (x, y, z): z is the height above the ground (a 2D body's z)
    ENTITY_FIELD_FILL,          // LOOK: the fill colour as text ("#RRGGBB" or a name, Colour_ParseText)
    ENTITY_FIELD_LINE,          // LOOK: the edge colour
    ENTITY_FIELD_LINE_WIDTH,    // LOOK: its outline width in pixels
    ENTITY_FIELD_EMISSIVE,      // LOOK: the glow
    ENTITY_FIELD_SHARED_COUNT,
    ENTITY_FIELD_ACCEL = ENTITY_FIELD_SHARED_COUNT, // 2D only from here on
    ENTITY_FIELD_MOMENTUM,
    ENTITY_FIELD_ANG_VEL,
    ENTITY_FIELD_ANG_ACCEL,
    ENTITY_FIELD_ROTATION, // Degrees; the entity stores radians
    ENTITY_FIELD_BASIS_U,
    ENTITY_FIELD_BASIS_V
} EntityField;

// The 3D body field behind each shared EntityField.
static const Body3dField s_body_keys[ENTITY_FIELD_SHARED_COUNT] = {
    [ENTITY_FIELD_MASS] = BODY3D_FIELD_MASS,
    [ENTITY_FIELD_RESTITUTION] = BODY3D_FIELD_RESTITUTION,
    [ENTITY_FIELD_FRICTION] = BODY3D_FIELD_FRICTION,
    [ENTITY_FIELD_VEL] = BODY3D_FIELD_VEL,
    [ENTITY_FIELD_GRAVITY_SCALE] = BODY3D_FIELD_GRAVITY_SCALE,
    [ENTITY_FIELD_POS] = BODY3D_FIELD_POS,
    [ENTITY_FIELD_FILL] = BODY3D_FIELD_FILL,
    [ENTITY_FIELD_LINE] = BODY3D_FIELD_LINE,
    [ENTITY_FIELD_LINE_WIDTH] = BODY3D_FIELD_LINE_WIDTH,
    [ENTITY_FIELD_EMISSIVE] = BODY3D_FIELD_EMISSIVE,
};

// Text of the fill and line fields (the binding core copies a string value straight away).
static char s_colour_text[2][16];

Body2d *EntityFields_SelectedBody(void)
{
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        return NULL;
    }
    Body2d *object = PanelShared_ResolveEntityRef(ref);
    return (object && object->id != INVALID_ENTITY_ID) ? object : NULL;
}

// The id of an ENTITY ref when it names a live 2D body or a live 3D body (Universe_FindEntity), else
// INVALID_ENTITY_ID. The COMP view works on ids (components are keyed by id), so it serves both kinds.
EntityId EntityFields_LiveId(TargetRef ref)
{
    return (ref.kind == TARGET_KIND_ENTITY && Universe_FindEntity(&G_Universe, ref.as.entity, NULL)) ? ref.as.entity
                                                                                                    : INVALID_ENTITY_ID;
}
// The id of the primary selected entity or 3D body (EntityFields_LiveId), or INVALID_ENTITY_ID.
EntityId EntityFields_SelectedId(void)
{
    TargetRef ref;
    return PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ? EntityFields_LiveId(ref) : INVALID_ENTITY_ID;
}
// Read one field of a 2D body (the Body2d members the rows are shown over).
static BindingValue QueryEntity(const Body2d *object, EntityField key)
{
    switch (key)
    {
    case ENTITY_FIELD_MASS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->mass};
    case ENTITY_FIELD_RESTITUTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->restitution};
    case ENTITY_FIELD_FRICTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->friction};
    case ENTITY_FIELD_VEL:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = {object->velocity.x, object->velocity.y, object->vz}};
    case ENTITY_FIELD_GRAVITY_SCALE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->gravity_scale};
    case ENTITY_FIELD_POS:
        return (BindingValue){.type = BIND_VECTOR3D,
                              .as.v3 = {object->anchor_position.x, object->anchor_position.y, object->z}};
    case ENTITY_FIELD_FILL:
    case ENTITY_FIELD_LINE:
    {
        const bool fill = key == ENTITY_FIELD_FILL;
        char *text = s_colour_text[fill ? 0 : 1];
        Colour_FormatText(fill ? object->fill_colour : object->line_colour, text, sizeof s_colour_text[0]);
        return (BindingValue){.type = BIND_STRING, .as.s = text};
    }
    case ENTITY_FIELD_LINE_WIDTH:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->line_width};
    case ENTITY_FIELD_EMISSIVE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->emissive};
    case ENTITY_FIELD_ACCEL:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->acceleration};
    case ENTITY_FIELD_MOMENTUM:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->momentum};
    case ENTITY_FIELD_ANG_VEL:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->angular_velocity};
    case ENTITY_FIELD_ANG_ACCEL:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->angular_acceleration};
    case ENTITY_FIELD_ROTATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->rotation * DEGREES_PER_RADIAN};
    case ENTITY_FIELD_BASIS_U:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->local_axis_x};
    case ENTITY_FIELD_BASIS_V:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->local_axis_y};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Read one field (an EntityField key) of the selection's primary: a 3D body's, a 2D body's, or "-" with neither.
// A key only a 2D body has reads BIND_NONE for a 3D body (the row is hidden then).
static BindingValue EntityFields_Query(int key)
{
    if (key < 0 || key > ENTITY_FIELD_BASIS_V)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    if (Body3dFields_SelectedBody())
    {
        return key < ENTITY_FIELD_SHARED_COUNT ? Body3dFields_Query(s_body_keys[key]) : (BindingValue){.type = BIND_NONE};
    }
    const Body2d *object = EntityFields_SelectedBody();
    if (!object)
    {
        // A string, not BIND_NONE: BIND_NONE would leave the last selection's value on show.
        return (BindingValue){.type = BIND_STRING, .as.s = UI_NO_VALUE_TEXT};
    }
    return QueryEntity(object, (EntityField)key);
}

// Apply an edit to the selected 2D body. The plane vectors and their height axis are split back into the two members
// they are shown over. The number fields take what is typed (as a 2D body's always have); the vectors must be finite
// and the look is clamped or parsed as before. False (the field reverts) for a wrong type, an invalid value or a
// read-only field.
static bool WriteEntity(Body2d *object, EntityField key, BindingValue value)
{
    switch (key)
    {
    case ENTITY_FIELD_MASS:
    case ENTITY_FIELD_RESTITUTION:
    case ENTITY_FIELD_FRICTION:
    case ENTITY_FIELD_GRAVITY_SCALE:
    case ENTITY_FIELD_ANG_VEL:
    case ENTITY_FIELD_ROTATION:
    {
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        const float f = value.as.f;
        if (key == ENTITY_FIELD_MASS)
        {
            object->mass = f;
        }
        else if (key == ENTITY_FIELD_RESTITUTION)
        {
            object->restitution = f;
        }
        else if (key == ENTITY_FIELD_FRICTION)
        {
            object->friction = f;
        }
        else if (key == ENTITY_FIELD_GRAVITY_SCALE)
        {
            object->gravity_scale = f;
        }
        else if (key == ENTITY_FIELD_ANG_VEL)
        {
            object->angular_velocity = f;
        }
        else
        {
            object->rotation = f / DEGREES_PER_RADIAN; // Degrees typed, radians stored
        }
        return true;
    }
    case ENTITY_FIELD_VEL:
    case ENTITY_FIELD_POS:
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        if (key == ENTITY_FIELD_VEL)
        {
            object->velocity = (Vector2d){value.as.v3.x, value.as.v3.y};
            object->vz = value.as.v3.z;
        }
        else
        {
            object->anchor_position = (Vector2d){value.as.v3.x, value.as.v3.y};
            object->z = value.as.v3.z;
        }
        return true;
    case ENTITY_FIELD_ACCEL:
    case ENTITY_FIELD_MOMENTUM:
    case ENTITY_FIELD_BASIS_U:
    case ENTITY_FIELD_BASIS_V:
    {
        if (value.type != BIND_VECTOR2D)
        {
            return false;
        }
        Vector2d *target = key == ENTITY_FIELD_ACCEL      ? &object->acceleration
                           : key == ENTITY_FIELD_MOMENTUM ? &object->momentum
                           : key == ENTITY_FIELD_BASIS_U  ? &object->local_axis_x
                                                          : &object->local_axis_y;
        *target = value.as.v;
        return true;
    }
    case ENTITY_FIELD_FILL:
    case ENTITY_FIELD_LINE:
    {
        // "#RRGGBB", "#RRGGBBAA" or a palette name; anything else is refused.
        ColourRgba parsed;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &parsed))
        {
            return false;
        }
        *(key == ENTITY_FIELD_FILL ? &object->fill_colour : &object->line_colour) = parsed;
        return true;
    }
    case ENTITY_FIELD_LINE_WIDTH:
    case ENTITY_FIELD_EMISSIVE:
        // Clamped to the field's range (the field re-reads the clamped value); anything that is not a number is refused.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        if (key == ENTITY_FIELD_EMISSIVE)
        {
            object->emissive = Body2d_ClampEmissive(value.as.f);
        }
        else
        {
            object->line_width = Body2d_ClampLineWidth(value.as.f);
        }
        return true;
    default:
        return false; // Read-only (the angular acceleration)
    }
}

// Apply an edit (an EntityField key) to the selection's primary: a 3D body (its own validation, in
// Body3dFields_Write) or a 2D body (WriteEntity). False (the field reverts) with neither, or for a key only a 2D
// entity has when the primary is a 3D body.
static bool EntityFields_Write(int key, BindingValue value)
{
    if (key < 0 || key > ENTITY_FIELD_BASIS_V)
    {
        return false;
    }
    if (Body3dFields_SelectedBody())
    {
        return key < ENTITY_FIELD_SHARED_COUNT && Body3dFields_Write(s_body_keys[key], value);
    }
    Body2d *object = EntityFields_SelectedBody();
    return object && WriteEntity(object, (EntityField)key, value);
}

UIBinding EntityFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        EntityField key;
        BindingValueType type;
        bool writable;
    } bindings[] = {
        {"sm.entity.mass", ENTITY_FIELD_MASS, BIND_FLOAT, true},
        {"sm.entity.restitution", ENTITY_FIELD_RESTITUTION, BIND_FLOAT, true},
        {"sm.entity.friction", ENTITY_FIELD_FRICTION, BIND_FLOAT, true},
        {"sm.entity.vel", ENTITY_FIELD_VEL, BIND_VECTOR3D, true},
        {"sm.entity.gravity_scale", ENTITY_FIELD_GRAVITY_SCALE, BIND_FLOAT, true},
        {"sm.entity.pos", ENTITY_FIELD_POS, BIND_VECTOR3D, true},
        {"sm.entity.fill", ENTITY_FIELD_FILL, BIND_STRING, true},
        {"sm.entity.line", ENTITY_FIELD_LINE, BIND_STRING, true},
        {"sm.entity.line_width", ENTITY_FIELD_LINE_WIDTH, BIND_FLOAT, true},
        {"sm.entity.emissive", ENTITY_FIELD_EMISSIVE, BIND_FLOAT, true},
        {"sm.entity.accel", ENTITY_FIELD_ACCEL, BIND_VECTOR2D, true},
        {"sm.entity.momentum", ENTITY_FIELD_MOMENTUM, BIND_VECTOR2D, true},
        {"sm.entity.ang_vel", ENTITY_FIELD_ANG_VEL, BIND_FLOAT, true},
        {"sm.entity.ang_accel", ENTITY_FIELD_ANG_ACCEL, BIND_FLOAT, false},
        {"sm.entity.rotation", ENTITY_FIELD_ROTATION, BIND_FLOAT, true},
        {"sm.entity.basis_u", ENTITY_FIELD_BASIS_U, BIND_VECTOR2D, true},
        {"sm.entity.basis_v", ENTITY_FIELD_BASIS_V, BIND_VECTOR2D, true},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = EntityFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? EntityFields_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
