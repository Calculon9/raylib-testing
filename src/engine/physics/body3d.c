/**********************************************************************************************
*
BODY 3D MODULE (implementation)
*
**********************************************************************************************/
#include "physics/body3d.h"

#include <math.h>
#include "physics/newtonoid.h" // NEWTONOID_DEFAULT_LINE_WIDTH / NEWTONOID_MAX_LINE_WIDTH (a 2D entity's outline rules)

// Whether every component of v is finite.
static bool Vector3dIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

// The diagonal matrix with d on its diagonal.
static Basis3d DiagonalBasis(Vector3d d)
{
    return (Basis3d){{d.x, 0.0f, 0.0f}, {0.0f, d.y, 0.0f}, {0.0f, 0.0f, d.z}};
}

// The z of the cross product (b - a) x (c - a): > 0 when a, b, c turn counter-clockwise.
static float Turn(Vector2d a, Vector2d b, Vector2d c)
{
    return ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
}

// Most points ConvexHull2d takes: a prism's corners seen from above (top and bottom).
#define HULL2D_MAX_POINTS (2 * BODY3D_MAX_HULL_POINTS)

// The convex hull of `count` points into `out` (counter-clockwise, no collinear corners), by the monotone chain:
// sort the points by x (then y), build the lower hull left to right and the upper hull right to left, each time
// dropping the last corner while it does not turn left. Returns the hull's corner count (0 for invalid input).
static int ConvexHull2d(const Vector2d *points, int count, Vector2d *out)
{
    if (count < 3 || count > HULL2D_MAX_POINTS)
    {
        return 0;
    }
    Vector2d sorted[HULL2D_MAX_POINTS];
    for (int i = 0; i < count; i++)
    {
        // Insertion sort: at most 16 points.
        Vector2d p = points[i];
        int j = i;
        while (j > 0 && (sorted[j - 1].x > p.x || (sorted[j - 1].x == p.x && sorted[j - 1].y > p.y)))
        {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = p;
    }
    Vector2d hull[2 * HULL2D_MAX_POINTS];
    int k = 0;
    for (int i = 0; i < count; i++) // Lower hull
    {
        while (k >= 2 && Turn(hull[k - 2], hull[k - 1], sorted[i]) <= 1e-9f)
        {
            k--;
        }
        hull[k++] = sorted[i];
    }
    for (int i = count - 2, lower = k + 1; i >= 0; i--) // Upper hull
    {
        while (k >= lower && Turn(hull[k - 2], hull[k - 1], sorted[i]) <= 1e-9f)
        {
            k--;
        }
        hull[k++] = sorted[i];
    }
    k--; // The last point repeats the first
    for (int i = 0; i < k; i++)
    {
        out[i] = hull[i];
    }
    return (k >= 3) ? k : 0;
}

// The area integrals of a counter-clockwise polygon about the origin, summed over its edges (each edge with the origin
// is a triangle of signed area cross / 2): the area, the first moments (for the centroid) and the second moments
// sum_x2 = integral of x^2, sum_y2 = of y^2, sum_xy = of x y over the area.
typedef struct PolygonMoments
{
    float area, first_x, first_y, sum_x2, sum_y2, sum_xy;
} PolygonMoments;

static PolygonMoments PolygonMomentsOf(const Vector2d *p, int count)
{
    PolygonMoments m = {0};
    for (int i = 0; i < count; i++)
    {
        Vector2d a = p[i];
        Vector2d b = p[(i + 1) % count];
        float cross = (a.x * b.y) - (b.x * a.y);
        m.area += cross * 0.5f;
        m.first_x += (a.x + b.x) * cross / 6.0f;
        m.first_y += (a.y + b.y) * cross / 6.0f;
        m.sum_x2 += ((a.x * a.x) + (a.x * b.x) + (b.x * b.x)) * cross / 12.0f;
        m.sum_y2 += ((a.y * a.y) + (a.y * b.y) + (b.y * b.y)) * cross / 12.0f;
        m.sum_xy += ((a.x * b.y) + (2.0f * a.x * a.y) + (2.0f * b.x * b.y) + (b.x * a.y)) * cross / 24.0f;
    }
    return m;
}

bool Body3d_Make(const Body3dParams *params, Body3d *out)
{
    if (!params || !out || params->shape < 0 || params->shape >= BODY3D_SHAPE_COUNT)
    {
        return false;
    }
    const Vector3d h = params->half_extents;
    bool size_ok = false;
    switch (params->shape)
    {
    case BODY3D_SHAPE_SPHERE:
        size_ok = isfinite(h.x) && h.x > 0.0f;
        break;
    case BODY3D_SHAPE_BOX:
        size_ok = Vector3dIsFinite(h) && h.x > 0.0f && h.y > 0.0f && h.z > 0.0f;
        break;
    default:
        size_ok = isfinite(h.z) && h.z > 0.0f && params->hull_count >= 3 && params->hull_count <= BODY3D_MAX_HULL_POINTS;
        for (int i = 0; size_ok && i < params->hull_count; i++)
        {
            size_ok = isfinite(params->hull_points[i].x) && isfinite(params->hull_points[i].y);
        }
        break;
    }
    if (!size_ok || !isfinite(params->mass) || params->mass < 0.0f || !Vector3dIsFinite(params->position) ||
        !Vector3dIsFinite(params->linear_velocity) || !Vector3dIsFinite(params->angular_velocity) ||
        !isfinite(params->restitution) || params->restitution < 0.0f || params->restitution > 1.0f ||
        !isfinite(params->friction) || params->friction < 0.0f)
    {
        return false;
    }

    Body3d body = {0};
    body.shape = params->shape;
    body.position = params->position;
    body.orientation = Quaternion_Normalize(params->orientation);
    body.linear_velocity = params->linear_velocity;
    body.angular_velocity = params->angular_velocity;
    body.restitution = params->restitution;
    body.friction = params->friction;
    body.flags = params->has_flags ? params->flags : Body3d_DefaultFlags();
    if (params->sensor)
    {
        body.flags.capabilities |= ENTITY_CAPABILITY_SENSOR;
    }
    body.fill_colour = params->fill_colour;
    body.line_colour = params->line_colour;
    body.emissive = (isfinite(params->emissive) && params->emissive > 0.0f) ? params->emissive : 0.0f;
    // A 2D entity's defaults when not given: full gravity, the default outline (a non-finite value also gives them).
    body.gravity_scale = (params->has_gravity_scale && isfinite(params->gravity_scale)) ? params->gravity_scale : 1.0f;
    body.line_width = (params->has_line_width && isfinite(params->line_width))
                          ? fminf(fmaxf(params->line_width, 0.0f), NEWTONOID_MAX_LINE_WIDTH)
                          : NEWTONOID_DEFAULT_LINE_WIDTH;
    const float m = params->mass;
    body.mass = m;

    // Shape, then the inertia tensor of the solid about its centre and own axes.
    Basis3d inertia = DiagonalBasis((Vector3d){1.0f, 1.0f, 1.0f});
    if (params->shape == BODY3D_SHAPE_SPHERE)
    {
        body.half_extents = (Vector3d){h.x, h.x, h.x};
        float i = 0.4f * m * h.x * h.x;
        inertia = DiagonalBasis((Vector3d){i, i, i});
    }
    else if (params->shape == BODY3D_SHAPE_BOX)
    {
        body.half_extents = h;
        // A box of half extents a, b, c: about x, m/12 ((2b)^2 + (2c)^2) = m/3 (b^2 + c^2), and so on.
        inertia = DiagonalBasis((Vector3d){(m / 3.0f) * ((h.y * h.y) + (h.z * h.z)), (m / 3.0f) * ((h.x * h.x) + (h.z * h.z)),
                                           (m / 3.0f) * ((h.x * h.x) + (h.y * h.y))});
    }
    else
    {
        // The footprint's convex hull, moved so its area centroid is at 0, 0 (the body's position is its centre of mass).
        body.hull_count = ConvexHull2d(params->hull_points, params->hull_count, body.hull_points);
        PolygonMoments raw = PolygonMomentsOf(body.hull_points, body.hull_count);
        if (body.hull_count < 3 || !(raw.area > 1e-6f))
        {
            return false;
        }
        Vector2d centroid = {raw.first_x / raw.area, raw.first_y / raw.area};
        // A footprint already centred (a saved body's) is left exactly as it is: taking away a rounding-sized centroid
        // would move its corners by a hair on every load.
        if (fabsf(centroid.x) < 1e-5f && fabsf(centroid.y) < 1e-5f)
        {
            centroid = (Vector2d){0.0f, 0.0f};
        }
        float reach_x = 0.0f, reach_y = 0.0f;
        for (int i = 0; i < body.hull_count; i++)
        {
            body.hull_points[i] = VectorDiff_2d(body.hull_points[i], centroid);
            reach_x = fmaxf(reach_x, fabsf(body.hull_points[i].x));
            reach_y = fmaxf(reach_y, fabsf(body.hull_points[i].y));
        }
        body.half_extents = (Vector3d){reach_x, reach_y, h.z};

        // A prism of height H over a footprint of area A, density rho = m / (A H). With the footprint's second moments
        // Sxx = integral x^2, Syy = y^2, Sxy = x y (about its centroid) and integral z^2 over the height = H^3 / 12:
        //   Ixx = rho (H Syy + A H^3 / 12), Iyy = rho (H Sxx + A H^3 / 12), Izz = rho H (Sxx + Syy),
        //   and the product of inertia -rho H Sxy between x and y (none with z: the prism is symmetric in z).
        PolygonMoments c = PolygonMomentsOf(body.hull_points, body.hull_count);
        const float height = 2.0f * h.z;
        const float rho = (m > 0.0f) ? m / (c.area * height) : 0.0f;
        const float cap = c.area * height * height * height / 12.0f;
        float ixx = rho * ((height * c.sum_y2) + cap);
        float iyy = rho * ((height * c.sum_x2) + cap);
        float izz = rho * height * (c.sum_x2 + c.sum_y2);
        float ixy = -rho * height * c.sum_xy;
        inertia = (Basis3d){{ixx, ixy, 0.0f}, {ixy, iyy, 0.0f}, {0.0f, 0.0f, izz}};
    }

    // Mass properties: zero mass is a static body (zero inverses).
    if (m > 0.0f)
    {
        Basis3d inverse;
        if (!Basis3d_Invert(inertia, &inverse))
        {
            return false;
        }
        body.inv_mass = 1.0f / m;
        body.inv_inertia_local = inverse;
    }
    // Its native state from its flags (a sensor, held still); a body just made is never held, so nothing is rebuilt.
    Body3d_ApplyFlags(&body);
    *out = body;
    return true;
}

Body3dFlags Body3d_DefaultFlags(void)
{
    return (Body3dFlags){.roles = ENTITY_ROLE_NEWTONOID,
                         .collision_role_mask = ENTITY_DEFAULT_COLLISION_ROLE_MASK,
                         .capabilities = ENTITY_CAPABILITY_NONE,
                         .constraints = ENTITY_CONSTRAINT_NONE,
                         .status_flags = ENTITY_STATUS_FLAG_ALIVE | ENTITY_STATUS_DEFAULT_PRESENTATION};
}

void Body3d_ApplyFlags(Body3d *body)
{
    if (!body)
    {
        return;
    }
    body->sensor = (body->flags.capabilities & ENTITY_CAPABILITY_SENSOR) ||
                   (body->flags.constraints & ENTITY_CONSTRAINT_NO_CONTACT_RESPONSE);
    if (body->flags.constraints & (ENTITY_CONSTRAINT_STATIC | ENTITY_CONSTRAINT_PINNED))
    {
        // Held: nothing moves it and gravity does not pull it. Its mass stays, for when it is let go.
        body->inv_mass = 0.0f;
        body->inv_inertia_local = (Basis3d){{0}};
        body->linear_velocity = ZERO_VECTOR_3D;
        body->angular_velocity = ZERO_VECTOR_3D;
        return;
    }
    if (body->inv_mass <= 0.0f && body->mass > 0.0f)
    {
        // Let go: its mass properties made again from its kept mass and shape (the fresh body is not held, so this
        // does not come back here).
        const Body3dParams params = Body3d_ParamsOf(body);
        Body3d fresh;
        if (Body3d_Make(&params, &fresh))
        {
            body->inv_mass = fresh.inv_mass;
            body->inv_inertia_local = fresh.inv_inertia_local;
        }
    }
}

bool Body3d_FlagsCollide(const Body3dFlags *a, const Body3dFlags *b)
{
    return (a->collision_role_mask & b->roles) && (b->collision_role_mask & a->roles);
}

Basis3d Body3d_WorldInverseInertia(const Body3d *body)
{
    // R * I^-1 * R^T: the tensor taken from the body's axes to the world's.
    Basis3d r = Quaternion_ToBasis(body->orientation);
    return Basis3d_Multiply(Basis3d_Multiply(r, body->inv_inertia_local), Basis3d_Transpose(r));
}

float Body3d_BoundingRadius(const Body3d *body)
{
    if (body->shape == BODY3D_SHAPE_SPHERE)
    {
        return body->half_extents.x;
    }
    if (body->shape == BODY3D_SHAPE_HULL)
    {
        float reach_sq = 0.0f;
        for (int i = 0; i < body->hull_count; i++)
        {
            Vector2d p = body->hull_points[i];
            reach_sq = fmaxf(reach_sq, (p.x * p.x) + (p.y * p.y));
        }
        return sqrtf(reach_sq + (body->half_extents.z * body->half_extents.z));
    }
    return VectorMagnitude_3d(body->half_extents);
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

int Body3d_HullCorners(const Body3d *body, Vector3d out_corners[2 * BODY3D_MAX_HULL_POINTS])
{
    if (body->shape != BODY3D_SHAPE_HULL)
    {
        return 0;
    }
    Basis3d r = Quaternion_ToBasis(body->orientation);
    Vector3d up = VectorScale_3d(r.basis_w, body->half_extents.z);
    for (int i = 0; i < body->hull_count; i++)
    {
        Vector3d across = VectorSum_3d(VectorScale_3d(r.basis_u, body->hull_points[i].x),
                                       VectorScale_3d(r.basis_v, body->hull_points[i].y));
        Vector3d middle = VectorSum_3d(body->position, across);
        out_corners[i] = VectorDiff_3d(middle, up);
        out_corners[body->hull_count + i] = VectorSum_3d(middle, up);
    }
    return body->hull_count;
}

int Body3d_Footprint(const Body3d *body, Vector2d out_points[BODY3D_MAX_HULL_POINTS])
{
    if (body->shape == BODY3D_SHAPE_HULL)
    {
        for (int i = 0; i < body->hull_count; i++)
        {
            out_points[i] = body->hull_points[i];
        }
        return body->hull_count;
    }
    if (body->shape == BODY3D_SHAPE_BOX)
    {
        // The box's cross-section, counter-clockwise from its -x -y corner (its centroid is its centre).
        const float hx = body->half_extents.x;
        const float hy = body->half_extents.y;
        out_points[0] = (Vector2d){-hx, -hy};
        out_points[1] = (Vector2d){hx, -hy};
        out_points[2] = (Vector2d){hx, hy};
        out_points[3] = (Vector2d){-hx, hy};
        return 4;
    }
    return 0;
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

void Body3d_Wake(Body3d *body)
{
    if (body)
    {
        body->asleep = false;
        body->sleep_timer = 0.0f;
    }
}

Body3dParams Body3d_ParamsOf(const Body3d *body)
{
    Body3dParams params = {.shape = body->shape,
                           .half_extents = body->half_extents,
                           .hull_count = body->hull_count,
                           .position = body->position,
                           .orientation = body->orientation,
                           .linear_velocity = body->linear_velocity,
                           .angular_velocity = body->angular_velocity,
                           .mass = body->mass,
                           .restitution = body->restitution,
                           .friction = body->friction,
                           .has_flags = true, // The flags hold its sensor (the native field is derived)
                           .flags = body->flags,
                           .fill_colour = body->fill_colour,
                           .line_colour = body->line_colour,
                           .emissive = body->emissive,
                           .has_gravity_scale = true,
                           .gravity_scale = body->gravity_scale,
                           .has_line_width = true,
                           .line_width = body->line_width};
    for (int i = 0; i < body->hull_count && i < BODY3D_MAX_HULL_POINTS; i++)
    {
        params.hull_points[i] = body->hull_points[i];
    }
    return params;
}

int Body3d_OutlineFromAbove(const Body3d *body, Vector2d out_points[BODY3D_MAX_OUTLINE_POINTS], float *out_base,
                            float *out_top)
{
    Vector2d projected[HULL2D_MAX_POINTS];
    int count = 0;
    if (body->shape == BODY3D_SHAPE_SPHERE)
    {
        // A ball looks round from above whatever its turn: a circle of its radius, its height its diameter.
        const float r = body->half_extents.x;
        for (int i = 0; i < BODY3D_MAX_HULL_POINTS; i++)
        {
            float angle = (2.0f * 3.14159265f) * (float)i / (float)BODY3D_MAX_HULL_POINTS;
            out_points[i] = (Vector2d){body->position.x + (r * cosf(angle)), body->position.y + (r * sinf(angle))};
        }
        *out_base = body->position.z - r;
        *out_top = body->position.z + r;
        return BODY3D_MAX_HULL_POINTS;
    }
    // A box or hull: its corners, dropped onto the floor plane, wrapped.
    Vector3d corners[2 * BODY3D_MAX_HULL_POINTS];
    count = (body->shape == BODY3D_SHAPE_BOX) ? (Body3d_BoxCorners(body, corners), 8) : 2 * Body3d_HullCorners(body, corners);
    float base = INFINITY, top = -INFINITY;
    for (int i = 0; i < count; i++)
    {
        projected[i] = (Vector2d){corners[i].x, corners[i].y};
        base = fminf(base, corners[i].z);
        top = fmaxf(top, corners[i].z);
    }
    *out_base = base;
    *out_top = top;
    return ConvexHull2d(projected, count, out_points);
}
