/**********************************************************************************************
*
BODY 3D MODULE (implementation)
*
**********************************************************************************************/
#include "physics/body3d.h"

#include <math.h>

// Whether every component of v is finite.
static bool Vector3dIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

bool Body3d_Make(const Body3dParams *params, Body3d *out)
{
    if (!params || !out || params->shape < 0 || params->shape >= BODY3D_SHAPE_COUNT)
    {
        return false;
    }
    const Vector3d h = params->half_extents;
    bool size_ok = (params->shape == BODY3D_SHAPE_SPHERE) ? (isfinite(h.x) && h.x > 0.0f)
                                                          : (Vector3dIsFinite(h) && h.x > 0.0f && h.y > 0.0f && h.z > 0.0f);
    if (!size_ok || !isfinite(params->mass) || params->mass < 0.0f || !Vector3dIsFinite(params->position) ||
        !Vector3dIsFinite(params->linear_velocity) || !Vector3dIsFinite(params->angular_velocity) ||
        !isfinite(params->restitution) || params->restitution < 0.0f || params->restitution > 1.0f ||
        !isfinite(params->friction) || params->friction < 0.0f)
    {
        return false;
    }

    Body3d body = {0};
    body.shape = params->shape;
    body.half_extents = (params->shape == BODY3D_SHAPE_SPHERE) ? (Vector3d){h.x, h.x, h.x} : h;
    body.position = params->position;
    body.orientation = Quaternion_Normalize(params->orientation);
    body.linear_velocity = params->linear_velocity;
    body.angular_velocity = params->angular_velocity;
    body.restitution = params->restitution;
    body.friction = params->friction;
    body.fill_colour = params->fill_colour;
    body.line_colour = params->line_colour;

    // Mass properties: zero mass is a static body (zero inverses); otherwise the solid shape's diagonal inertia.
    if (params->mass > 0.0f)
    {
        const float m = params->mass;
        Vector3d inertia;
        if (params->shape == BODY3D_SHAPE_SPHERE)
        {
            float i = 0.4f * m * h.x * h.x;
            inertia = (Vector3d){i, i, i};
        }
        else
        {
            // A box of half extents a, b, c: about x, m/12 ((2b)^2 + (2c)^2) = m/3 (b^2 + c^2), and so on.
            inertia = (Vector3d){(m / 3.0f) * ((h.y * h.y) + (h.z * h.z)), (m / 3.0f) * ((h.x * h.x) + (h.z * h.z)),
                                 (m / 3.0f) * ((h.x * h.x) + (h.y * h.y))};
        }
        body.inv_mass = 1.0f / m;
        body.inv_inertia_local = (Vector3d){1.0f / inertia.x, 1.0f / inertia.y, 1.0f / inertia.z};
    }
    *out = body;
    return true;
}

Basis3d Body3d_WorldInverseInertia(const Body3d *body)
{
    // R * D * R^T: scale each column of R by the diagonal (R * D), then multiply by the transpose.
    Basis3d r = Quaternion_ToBasis(body->orientation);
    Basis3d rd = {VectorScale_3d(r.basis_u, body->inv_inertia_local.x), VectorScale_3d(r.basis_v, body->inv_inertia_local.y),
                  VectorScale_3d(r.basis_w, body->inv_inertia_local.z)};
    return Basis3d_Multiply(rd, Basis3d_Transpose(r));
}

float Body3d_BoundingRadius(const Body3d *body)
{
    return (body->shape == BODY3D_SHAPE_SPHERE) ? body->half_extents.x : VectorMagnitude_3d(body->half_extents);
}

bool Body3d_BoxCorners(const Body3d *body, Vector3d out_corners[8])
{
    if (body->shape != BODY3D_SHAPE_BOX)
    {
        return false;
    }
    // The body's own axes, scaled by the half extents, added or taken away by each corner's bits.
    Basis3d r = Quaternion_ToBasis(body->orientation);
    Vector3d ax = VectorScale_3d(r.basis_u, body->half_extents.x);
    Vector3d ay = VectorScale_3d(r.basis_v, body->half_extents.y);
    Vector3d az = VectorScale_3d(r.basis_w, body->half_extents.z);
    for (int i = 0; i < 8; i++)
    {
        Vector3d p = body->position;
        p = VectorSum_3d(p, VectorScale_3d(ax, (i & 1) ? 1.0f : -1.0f));
        p = VectorSum_3d(p, VectorScale_3d(ay, (i & 2) ? 1.0f : -1.0f));
        p = VectorSum_3d(p, VectorScale_3d(az, (i & 4) ? 1.0f : -1.0f));
        out_corners[i] = p;
    }
    return true;
}

Vector3d Body3d_PointVelocity(const Body3d *body, Vector3d point)
{
    Vector3d arm = VectorDiff_3d(point, body->position);
    return VectorSum_3d(body->linear_velocity, VectorCross_3d(body->angular_velocity, arm));
}

void Body3d_ApplyImpulse(Body3d *body, Vector3d impulse, Vector3d point, const Basis3d *world_inv_inertia)
{
    if (body->inv_mass <= 0.0f)
    {
        return;
    }
    // Linear: dv = J / m. Angular: dw = I^-1 (r x J).
    Vector3d arm = VectorDiff_3d(point, body->position);
    body->linear_velocity = VectorSum_3d(body->linear_velocity, VectorScale_3d(impulse, body->inv_mass));
    body->angular_velocity =
        VectorSum_3d(body->angular_velocity, Basis3d_MultiplyVector(*world_inv_inertia, VectorCross_3d(arm, impulse)));
}
