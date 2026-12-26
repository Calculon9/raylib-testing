/**********************************************************************************************
*
OBJECT FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/object_fields.h"

#include <math.h> // isfinite
#include <string.h>
#include "colour/colour.h"            // Colour_ParseText / Colour_FormatText (the LOOK colours)
#include "common/common.h"            // PI (the rotation is shown in degrees)
#include "entities/entity_id.h"       // INVALID_ENTITY_ID
#include "system/ui/body3d_fields.h"  // Body3dFields_SelectedBody / Query / Write (a 3D body's values)
#include "system/ui/panel_shared.h"   // PanelShared_PrimaryOfKind / ResolveEntityRef
#include "ui/ui.h"                    // UI_NO_VALUE_TEXT
#include "world/target_resolver.h"    // TargetRef

// Degrees per radian, for the ROTATION field (the entity stores radians).
#define OBJECT_DEGREES_PER_RADIAN (180.0f / PI)

// The fields, as binding keys. The first group exists for both kinds (OBJECT_FIELD_SHARED_COUNT of them, each with a
// Body3dField in s_body_keys); the rest only for a 2D entity.
typedef enum ObjectField
{
    OBJECT_FIELD_MASS = 0,
    OBJECT_FIELD_RESTITUTION,
    OBJECT_FIELD_FRICTION,
    OBJECT_FIELD_VEL,           // (x, y, z): z is the vertical speed (a 2D entity's vz)
    OBJECT_FIELD_GRAVITY_SCALE, // How strongly gravity pulls it (1 normal, 0 none, negative reversed)
    OBJECT_FIELD_POS,           // (x, y, z): z is the height above the ground (a 2D entity's z)
    OBJECT_FIELD_FILL,          // LOOK: the fill colour as text ("#RRGGBB" or a name, Colour_ParseText)
    OBJECT_FIELD_LINE,          // LOOK: the edge colour
    OBJECT_FIELD_LINE_WIDTH,    // LOOK: its outline width in pixels
    OBJECT_FIELD_EMISSIVE,      // LOOK: the glow
    OBJECT_FIELD_SHARED_COUNT,
    OBJECT_FIELD_ACCEL = OBJECT_FIELD_SHARED_COUNT, // 2D only from here on
    OBJECT_FIELD_MOMENTUM,
    OBJECT_FIELD_ANG_VEL,
    OBJECT_FIELD_ANG_ACCEL,
    OBJECT_FIELD_ROTATION, // Degrees; the entity stores radians
    OBJECT_FIELD_BASIS_U,
    OBJECT_FIELD_BASIS_V
} ObjectField;

// The 3D body field behind each shared ObjectField.
static const Body3dField s_body_keys[OBJECT_FIELD_SHARED_COUNT] = {
    [OBJECT_FIELD_MASS] = BODY3D_FIELD_MASS,
    [OBJECT_FIELD_RESTITUTION] = BODY3D_FIELD_RESTITUTION,
    [OBJECT_FIELD_FRICTION] = BODY3D_FIELD_FRICTION,
    [OBJECT_FIELD_VEL] = BODY3D_FIELD_VEL,
    [OBJECT_FIELD_GRAVITY_SCALE] = BODY3D_FIELD_GRAVITY_SCALE,
    [OBJECT_FIELD_POS] = BODY3D_FIELD_POS,
    [OBJECT_FIELD_FILL] = BODY3D_FIELD_FILL,
    [OBJECT_FIELD_LINE] = BODY3D_FIELD_LINE,
    [OBJECT_FIELD_LINE_WIDTH] = BODY3D_FIELD_LINE_WIDTH,
    [OBJECT_FIELD_EMISSIVE] = BODY3D_FIELD_EMISSIVE,
};

// Text of the fill and line fields (the binding core copies a string value straight away).
static char s_colour_text[2][16];

Newtonoid2d *ObjectFields_SelectedEntity(void)
{
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        return NULL;
    }
    Newtonoid2d *object = PanelShared_ResolveEntityRef(ref);
    return (object && object->id != INVALID_ENTITY_ID) ? object : NULL;
}

// Read one field of a 2D entity (the Newtonoid2d members the rows are shown over).
static BindingValue QueryEntity(const Newtonoid2d *object, ObjectField key)
{
    switch (key)
    {
    case OBJECT_FIELD_MASS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->mass};
    case OBJECT_FIELD_RESTITUTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->restitution};
    case OBJECT_FIELD_FRICTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->friction};
    case OBJECT_FIELD_VEL:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = {object->velocity.x, object->velocity.y, object->vz}};
    case OBJECT_FIELD_GRAVITY_SCALE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->gravity_scale};
    case OBJECT_FIELD_POS:
        return (BindingValue){.type = BIND_VECTOR3D,
                              .as.v3 = {object->anchor_position.x, object->anchor_position.y, object->z}};
    case OBJECT_FIELD_FILL:
    case OBJECT_FIELD_LINE:
    {
        const bool fill = key == OBJECT_FIELD_FILL;
        char *text = s_colour_text[fill ? 0 : 1];
        Colour_FormatText(fill ? object->fill_colour : object->line_colour, text, sizeof s_colour_text[0]);
        return (BindingValue){.type = BIND_STRING, .as.s = text};
    }
    case OBJECT_FIELD_LINE_WIDTH:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->line_width};
    case OBJECT_FIELD_EMISSIVE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->emissive};
    case OBJECT_FIELD_ACCEL:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->acceleration};
    case OBJECT_FIELD_MOMENTUM:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->momentum};
    case OBJECT_FIELD_ANG_VEL:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->angular_velocity};
    case OBJECT_FIELD_ANG_ACCEL:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->angular_acceleration};
    case OBJECT_FIELD_ROTATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = object->rotation * OBJECT_DEGREES_PER_RADIAN};
    case OBJECT_FIELD_BASIS_U:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->local_axis_x};
    case OBJECT_FIELD_BASIS_V:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = object->local_axis_y};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Read one field (an ObjectField key) of the selection's primary: a 3D body's, a 2D entity's, or "-" with neither.
// A key only a 2D entity has reads BIND_NONE for a 3D body (the row is hidden then).
static BindingValue ObjectFields_Query(int key)
{
    if (key < 0 || key > OBJECT_FIELD_BASIS_V)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    if (Body3dFields_SelectedBody())
    {
        return key < OBJECT_FIELD_SHARED_COUNT ? Body3dFields_Query(s_body_keys[key]) : (BindingValue){.type = BIND_NONE};
    }
    const Newtonoid2d *object = ObjectFields_SelectedEntity();
    if (!object)
    {
        // A string, not BIND_NONE: BIND_NONE would leave the last selection's value on show.
        return (BindingValue){.type = BIND_STRING, .as.s = UI_NO_VALUE_TEXT};
    }
    return QueryEntity(object, (ObjectField)key);
}

// Apply an edit to the selected 2D entity. The plane vectors and their height axis are split back into the two members
// they are shown over. The number fields take what is typed (as a 2D entity's always have); the vectors must be finite
// and the look is clamped or parsed as before. False (the field reverts) for a wrong type, an invalid value or a
// read-only field.
static bool WriteEntity(Newtonoid2d *object, ObjectField key, BindingValue value)
{
    switch (key)
    {
    case OBJECT_FIELD_MASS:
    case OBJECT_FIELD_RESTITUTION:
    case OBJECT_FIELD_FRICTION:
    case OBJECT_FIELD_GRAVITY_SCALE:
    case OBJECT_FIELD_ANG_VEL:
    case OBJECT_FIELD_ROTATION:
    {
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        const float f = value.as.f;
        if (key == OBJECT_FIELD_MASS)
        {
            object->mass = f;
        }
        else if (key == OBJECT_FIELD_RESTITUTION)
        {
            object->restitution = f;
        }
        else if (key == OBJECT_FIELD_FRICTION)
        {
            object->friction = f;
        }
        else if (key == OBJECT_FIELD_GRAVITY_SCALE)
        {
            object->gravity_scale = f;
        }
        else if (key == OBJECT_FIELD_ANG_VEL)
        {
            object->angular_velocity = f;
        }
        else
        {
            object->rotation = f / OBJECT_DEGREES_PER_RADIAN; // Degrees typed, radians stored
        }
        return true;
    }
    case OBJECT_FIELD_VEL:
    case OBJECT_FIELD_POS:
        if (value.type != BIND_VECTOR3D || !isfinite(value.as.v3.x) || !isfinite(value.as.v3.y) ||
            !isfinite(value.as.v3.z))
        {
            return false;
        }
        if (key == OBJECT_FIELD_VEL)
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
    case OBJECT_FIELD_ACCEL:
    case OBJECT_FIELD_MOMENTUM:
    case OBJECT_FIELD_BASIS_U:
    case OBJECT_FIELD_BASIS_V:
    {
        if (value.type != BIND_VECTOR2D)
        {
            return false;
        }
        Vector2d *target = key == OBJECT_FIELD_ACCEL      ? &object->acceleration
                           : key == OBJECT_FIELD_MOMENTUM ? &object->momentum
                           : key == OBJECT_FIELD_BASIS_U  ? &object->local_axis_x
                                                          : &object->local_axis_y;
        *target = value.as.v;
        return true;
    }
    case OBJECT_FIELD_FILL:
    case OBJECT_FIELD_LINE:
    {
        // "#RRGGBB", "#RRGGBBAA" or a palette name; anything else is refused.
        ColourRgba parsed;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &parsed))
        {
            return false;
        }
        *(key == OBJECT_FIELD_FILL ? &object->fill_colour : &object->line_colour) = parsed;
        return true;
    }
    case OBJECT_FIELD_LINE_WIDTH:
    case OBJECT_FIELD_EMISSIVE:
        // Clamped to the field's range (the field re-reads the clamped value); anything that is not a number is refused.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        if (key == OBJECT_FIELD_EMISSIVE)
        {
            object->emissive = Newtonoid_ClampEmissive(value.as.f);
        }
        else
        {
            object->line_width = Newtonoid_ClampLineWidth(value.as.f);
        }
        return true;
    default:
        return false; // Read-only (the angular acceleration)
    }
}

// Apply an edit (an ObjectField key) to the selection's primary: a 3D body (its own validation, in
// Body3dFields_Write) or a 2D entity (WriteEntity). False (the field reverts) with neither, or for a key only a 2D
// entity has when the primary is a 3D body.
static bool ObjectFields_Write(int key, BindingValue value)
{
    if (key < 0 || key > OBJECT_FIELD_BASIS_V)
    {
        return false;
    }
    if (Body3dFields_SelectedBody())
    {
        return key < OBJECT_FIELD_SHARED_COUNT && Body3dFields_Write(s_body_keys[key], value);
    }
    Newtonoid2d *object = ObjectFields_SelectedEntity();
    return object && WriteEntity(object, (ObjectField)key, value);
}

UIBinding ObjectFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        ObjectField key;
        BindingValueType type;
        bool writable;
    } bindings[] = {
        {"sm.obj.mass", OBJECT_FIELD_MASS, BIND_FLOAT, true},
        {"sm.obj.restitution", OBJECT_FIELD_RESTITUTION, BIND_FLOAT, true},
        {"sm.obj.friction", OBJECT_FIELD_FRICTION, BIND_FLOAT, true},
        {"sm.obj.vel", OBJECT_FIELD_VEL, BIND_VECTOR3D, true},
        {"sm.obj.gravity_scale", OBJECT_FIELD_GRAVITY_SCALE, BIND_FLOAT, true},
        {"sm.obj.pos", OBJECT_FIELD_POS, BIND_VECTOR3D, true},
        {"sm.obj.fill", OBJECT_FIELD_FILL, BIND_STRING, true},
        {"sm.obj.line", OBJECT_FIELD_LINE, BIND_STRING, true},
        {"sm.obj.line_width", OBJECT_FIELD_LINE_WIDTH, BIND_FLOAT, true},
        {"sm.obj.emissive", OBJECT_FIELD_EMISSIVE, BIND_FLOAT, true},
        {"sm.obj.accel", OBJECT_FIELD_ACCEL, BIND_VECTOR2D, true},
        {"sm.obj.momentum", OBJECT_FIELD_MOMENTUM, BIND_VECTOR2D, true},
        {"sm.obj.ang_vel", OBJECT_FIELD_ANG_VEL, BIND_FLOAT, true},
        {"sm.obj.ang_accel", OBJECT_FIELD_ANG_ACCEL, BIND_FLOAT, false},
        {"sm.obj.rotation", OBJECT_FIELD_ROTATION, BIND_FLOAT, true},
        {"sm.obj.basis_u", OBJECT_FIELD_BASIS_U, BIND_VECTOR2D, true},
        {"sm.obj.basis_v", OBJECT_FIELD_BASIS_V, BIND_VECTOR2D, true},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = ObjectFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? ObjectFields_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
