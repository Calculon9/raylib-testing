/**********************************************************************************************
*
BODY 3D FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/body3d_fields.h"

#include <math.h> // isfinite (the gravity scale)
#include <stdio.h>
#include <string.h>
#include "system/ui/panel_shared.h" // PanelShared_PrimaryOfKind
#include "world/target_resolver.h"  // TargetRef
#include "world/world3d.h"          // World3d_BodyOfId
#include "colour/colour.h"          // Colour_ParseText / Colour_FormatText (the LOOK colours)
#include "physics/newtonoid.h"     // NEWTONOID_MAX_EMISSIVE
#include "common/common.h"        // PI (the turns are shown in degrees)

// Degrees per radian, for the TURN field.
#define BODY3D_DEGREES_PER_RADIAN (180.0f / PI)

// The fields of the card, as binding keys.
typedef enum Body3dField
{
    BODY3D_FIELD_SHAPE = 0,
    BODY3D_FIELD_SIZE,
    BODY3D_FIELD_POS,
    BODY3D_FIELD_TURN,     // The orientation as turns about x, y and z in degrees (Quaternion_ToTurns)
    BODY3D_FIELD_VEL,
    BODY3D_FIELD_SPIN,
    BODY3D_FIELD_MASS,
    BODY3D_FIELD_RESTITUTION,
    BODY3D_FIELD_FRICTION,
    BODY3D_FIELD_STATE,
    BODY3D_FIELD_FILL,     // LOOK: the fill colour as text ("#RRGGBB" or a name, Colour_ParseText)
    BODY3D_FIELD_LINE,     // LOOK: the edge colour
    BODY3D_FIELD_EMISSIVE, // LOOK: the glow, 0 .. NEWTONOID_MAX_EMISSIVE
    BODY3D_FIELD_GRAVITY_SCALE, // How strongly gravity pulls it (as a 2D entity's Grav. scale)
    BODY3D_FIELD_LINE_WIDTH     // LOOK: its outline width in pixels, 0 .. NEWTONOID_MAX_LINE_WIDTH
} Body3dField;

// Text of the read-only fields (the query hands out a pointer into these).
static char s_shape_text[32];
static char s_state_text[32];
static char s_fill_text[16];
static char s_line_text[16];

Body3d *Body3dFields_SelectedBody(void)
{
    TargetRef ref;
    return PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ? World3d_BodyOfId(ref.as.entity, NULL) : NULL;
}

// The body's full size along its own axes: a box's extents, a sphere's diameter (in all three), a hull's footprint
// reach across x and y and its height.
static Vector3d BodySize(const Body3d *body)
{
    return VectorScale_3d(body->half_extents, 2.0f);
}

// Read one field of the selected body; BIND_NONE without one (the card is hidden then).
static BindingValue Body3dFields_Query(int key)
{
    const Body3d *body = Body3dFields_SelectedBody();
    if (!body)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    switch ((Body3dField)key)
    {
    case BODY3D_FIELD_SHAPE:
        if (body->shape == BODY3D_SHAPE_HULL)
        {
            snprintf(s_shape_text, sizeof s_shape_text, "Hull (%d corners)", body->hull_count);
        }
        else
        {
            snprintf(s_shape_text, sizeof s_shape_text, "%s", body->shape == BODY3D_SHAPE_BOX ? "Box" : "Sphere");
        }
        return (BindingValue){.type = BIND_STRING, .as.s = s_shape_text};
    case BODY3D_FIELD_SIZE:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = BodySize(body)};
    case BODY3D_FIELD_POS:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->position};
    case BODY3D_FIELD_TURN:
        return (BindingValue){.type = BIND_VECTOR3D,
                              .as.v3 = VectorScale_3d(Quaternion_ToTurns(body->orientation), BODY3D_DEGREES_PER_RADIAN)};
    case BODY3D_FIELD_VEL:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->linear_velocity};
    case BODY3D_FIELD_SPIN:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->angular_velocity};
    case BODY3D_FIELD_MASS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->mass};
    case BODY3D_FIELD_RESTITUTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->restitution};
    case BODY3D_FIELD_FRICTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->friction};
    case BODY3D_FIELD_STATE:
        snprintf(s_state_text, sizeof s_state_text, "%s%s%s", body->asleep ? "asleep" : "awake",
                 body->sensor ? ", sensor" : "", body->inv_mass <= 0.0f ? ", static" : "");
        return (BindingValue){.type = BIND_STRING, .as.s = s_state_text};
    case BODY3D_FIELD_FILL:
        Colour_FormatText(body->fill_colour, s_fill_text, sizeof s_fill_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_fill_text};
    case BODY3D_FIELD_LINE:
        Colour_FormatText(body->line_colour, s_line_text, sizeof s_line_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_line_text};
    case BODY3D_FIELD_EMISSIVE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->emissive};
    case BODY3D_FIELD_GRAVITY_SCALE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->gravity_scale};
    case BODY3D_FIELD_LINE_WIDTH:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->line_width};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Make the body again from `params` (Body3d_Make works the mass properties out), keeping its id. False (the body
// unchanged) when the params are refused, so the field reverts.
static bool RebuildBody(Body3d *body, const Body3dParams *params)
{
    Body3d rebuilt;
    if (!Body3d_Make(params, &rebuilt))
    {
        return false;
    }
    rebuilt.id = body->id;
    // Its components shape it again as they did (a locked portal stays held).
    World3d_ApplyAttachedComponents(&rebuilt);
    *body = rebuilt; // Awake (Body3d_Make makes an awake body)
    return true;
}

// The params with the size `size` (full size, as BodySize): a box's half extents, a sphere's radius from x, a hull's
// height from z and its footprint scaled so its reach across x and y matches. False for a size that is not positive.
static bool ResizeParams(const Body3d *body, Vector3d size, Body3dParams *params)
{
    if (!(size.x > 0.0f) || !(size.y > 0.0f) || !(size.z > 0.0f))
    {
        return false;
    }
    Vector3d half = VectorScale_3d(size, 0.5f);
    switch (body->shape)
    {
    case BODY3D_SHAPE_SPHERE:
        params->half_extents = (Vector3d){half.x, half.x, half.x};
        return true;
    case BODY3D_SHAPE_BOX:
        params->half_extents = half;
        return true;
    default:
    {
        // Scale the footprint about its centroid (at 0, 0) by the ratio of new to old reach on each axis.
        float scale_x = (body->half_extents.x > 0.0f) ? half.x / body->half_extents.x : 1.0f;
        float scale_y = (body->half_extents.y > 0.0f) ? half.y / body->half_extents.y : 1.0f;
        for (int i = 0; i < params->hull_count; i++)
        {
            params->hull_points[i] = (Vector2d){params->hull_points[i].x * scale_x, params->hull_points[i].y * scale_y};
        }
        params->half_extents = (Vector3d){0.0f, 0.0f, half.z};
        return true;
    }
    }
}

bool Body3dFields_Resize(Body3d *body, Vector3d size)
{
    if (!body)
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    return ResizeParams(body, size, &params) && RebuildBody(body, &params);
}

// Apply an edit to the selected body; false (the field reverts) for a wrong type, an invalid value or no body.
static bool Body3dFields_Write(int key, BindingValue value)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body)
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    switch ((Body3dField)key)
    {
    case BODY3D_FIELD_SIZE:
        return value.type == BIND_VECTOR3D && Body3dFields_Resize(body, value.as.v3);
    case BODY3D_FIELD_TURN:
        // Degrees in, a unit quaternion out; Body3d_Make refuses non-finite numbers, so the field reverts on those.
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        params.orientation = Quaternion_FromTurns(VectorScale_3d(value.as.v3, 1.0f / BODY3D_DEGREES_PER_RADIAN));
        return RebuildBody(body, &params);
    case BODY3D_FIELD_POS:
    case BODY3D_FIELD_VEL:
    case BODY3D_FIELD_SPIN:
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        if (key == BODY3D_FIELD_POS)
        {
            params.position = value.as.v3;
        }
        else if (key == BODY3D_FIELD_VEL)
        {
            params.linear_velocity = value.as.v3;
        }
        else
        {
            params.angular_velocity = value.as.v3;
        }
        return RebuildBody(body, &params); // Validates the numbers; the mass properties come out the same
    case BODY3D_FIELD_MASS:
    case BODY3D_FIELD_RESTITUTION:
    case BODY3D_FIELD_FRICTION:
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        if (key == BODY3D_FIELD_MASS)
        {
            params.mass = value.as.f;
        }
        else if (key == BODY3D_FIELD_RESTITUTION)
        {
            params.restitution = value.as.f;
        }
        else
        {
            params.friction = value.as.f;
        }
        return RebuildBody(body, &params);
    case BODY3D_FIELD_FILL:
    case BODY3D_FIELD_LINE:
    {
        // The look changes nothing in the physics: set in place, no rebuild.
        ColourRgba colour;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &colour))
        {
            return false;
        }
        *(key == BODY3D_FIELD_FILL ? &body->fill_colour : &body->line_colour) = colour;
        return true;
    }
    case BODY3D_FIELD_EMISSIVE:
        if (value.type != BIND_FLOAT || !(value.as.f >= 0.0f) || value.as.f > NEWTONOID_MAX_EMISSIVE)
        {
            return false;
        }
        body->emissive = value.as.f;
        return true;
    case BODY3D_FIELD_GRAVITY_SCALE:
        // Any finite scale, as a 2D entity's (negative reverses the pull); it acts from the next step, so wake it.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        body->gravity_scale = value.as.f;
        Body3d_Wake(body);
        return true;
    case BODY3D_FIELD_LINE_WIDTH:
        // The look only: set in place (0 hides the outline).
        if (value.type != BIND_FLOAT || !(value.as.f >= 0.0f) || value.as.f > NEWTONOID_MAX_LINE_WIDTH)
        {
            return false;
        }
        body->line_width = value.as.f;
        return true;
    default:
        return false; // Read-only
    }
}

UIBinding Body3dFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        Body3dField key;
        BindingValueType type;
        bool writable;
    } bindings[] = {
        {"sm.body.shape", BODY3D_FIELD_SHAPE, BIND_STRING, false},
        {"sm.body.size", BODY3D_FIELD_SIZE, BIND_VECTOR3D, true},
        {"sm.body.pos", BODY3D_FIELD_POS, BIND_VECTOR3D, true},
        {"sm.body.turn", BODY3D_FIELD_TURN, BIND_VECTOR3D, true},
        {"sm.body.vel", BODY3D_FIELD_VEL, BIND_VECTOR3D, true},
        {"sm.body.spin", BODY3D_FIELD_SPIN, BIND_VECTOR3D, true},
        {"sm.body.mass", BODY3D_FIELD_MASS, BIND_FLOAT, true},
        {"sm.body.restitution", BODY3D_FIELD_RESTITUTION, BIND_FLOAT, true},
        {"sm.body.friction", BODY3D_FIELD_FRICTION, BIND_FLOAT, true},
        {"sm.body.state", BODY3D_FIELD_STATE, BIND_STRING, false},
        {"sm.body.fill", BODY3D_FIELD_FILL, BIND_STRING, true},
        {"sm.body.line", BODY3D_FIELD_LINE, BIND_STRING, true},
        {"sm.body.emissive", BODY3D_FIELD_EMISSIVE, BIND_FLOAT, true},
        {"sm.body.gravity_scale", BODY3D_FIELD_GRAVITY_SCALE, BIND_FLOAT, true},
        {"sm.body.line_width", BODY3D_FIELD_LINE_WIDTH, BIND_FLOAT, true},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Body3dFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? Body3dFields_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
