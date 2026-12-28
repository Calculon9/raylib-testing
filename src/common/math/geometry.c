#include "math/geometry.h"
#include "common/log.h" // LOG_ERROR, LOG_WARN
#include "math/helpers.h"
#include <math.h>
#include <stdlib.h> // qsort
#include <string.h> // memcpy
#include "common/flag_names.h" // FlagName tables

// ShapeType name table (stable lower-case names used by saves). Single source for both directions.
static const FlagName s_shape_type_names[] = {
    {"auto", SHAPE_AUTO},
    {"triangle", SHAPE_TRIANGLE},
    {"square", SHAPE_SQUARE},
    {"circle", SHAPE_CIRCLE},
    {"ellipse", SHAPE_ELLIPSE},
    {"polygon", SHAPE_POLYGON},
    {"rectangle", SHAPE_RECTANGLE},
    {"triangle_equilateral", SHAPE_TRIANGLE_EQUILATERAL},
    {"triangle_isosceles", SHAPE_TRIANGLE_ISOSCELES},
    {"arrow", SHAPE_ARROW},
    {"rotor", SHAPE_ROTOR},
    {"gear", SHAPE_GEAR}};

// Name of a ShapeType, or NULL when the value is out of range.
const char *ShapeType_ToName(ShapeType type)
{
    return FlagNames_NameOf(s_shape_type_names, sizeof s_shape_type_names / sizeof s_shape_type_names[0], (int)type);
}

// ShapeType from a lower-case name. Returns false (leaving *out_type untouched) for an unknown name.
bool ShapeType_FromName(const char *lower_name, ShapeType *out_type)
{
    int value = 0;
    if (!out_type || !FlagNames_Find(s_shape_type_names, sizeof s_shape_type_names / sizeof s_shape_type_names[0], lower_name, &value))
    {
        return false;
    }
    *out_type = (ShapeType)value;
    return true;
}

LArray CreateVertices_Symmetric(int vertice_count, float radius_x, float radius_y)
{
    if (vertice_count <= 0)
    {
        if (vertice_count < 0)
        {
            LOG_ERROR("The provided number of contact vertices, %d, is invalid. Returning an empty surface.\n", vertice_count);
        }
        return MakeLArray(0, sizeof(Vector2d));
    }
    LArray points = MakeLArray(vertice_count, sizeof(Vector2d));
    // Equal angular spacing closes a regular polygon after one full turn:
    // angle_step = 2 * pi / vertex_count.
    float angle_step = (2.0f * PI) / vertice_count;

    for (int i = 0; i < vertice_count; i++)
    {
        float current_angle = i * angle_step;
        Vector2d p;
        p.x = radius_x * cosf(current_angle);
        p.y = radius_y * sinf(current_angle);
        LArray_Push(&points, &p);
    }
    CenterVerticesToExtents(&points);
    return points;
}

// Create a centred rotor outline by sampling a smooth radial blade profile.
LArray CreateVertices_Rotor(int blade_count, float radius_x, float radius_y)
{
    const int minimum_blades = 2;
    const int points_per_blade = 6;
    const int maximum_blades = MAX_SHAPE_VERTICES / points_per_blade;

    if (blade_count < minimum_blades || blade_count > maximum_blades ||
        radius_x <= 0.0f || radius_y <= 0.0f)
    {
        return MakeLArray(0, sizeof(Vector2d));
    }

    int vertex_count = blade_count * points_per_blade;
    LArray points = MakeLArray(vertex_count, sizeof(Vector2d));
    if (!points.items)
    {
        return points;
    }

    Vector2d *vert_ptr = (Vector2d *)points.items;
    float sector_step = (2.0f * PI) / (float)blade_count;
    // Each blade spans a fraction of the sector width to leave gaps between blades
    float half_blade_span = sector_step * 0.35f;

    int write_index = 0;
    for (int blade_index = 0; blade_index < blade_count; blade_index++)
    {
        float center_angle = (float)blade_index * sector_step;

        for (int point_index = 0; point_index < points_per_blade; point_index++)
        {
            // Normalize t from -1.0 (left edge of blade) to +1.0 (right edge of blade)
            float t = -1.0f + (2.0f * (float)point_index / (float)(points_per_blade - 1));

            // Curve the radius outwards toward the center tip of the blade (t = 0)
            // Float rounding can make the endpoint cosine slightly negative;
            // clamp it before applying a fractional power to keep vertices finite.
            float blade_lobe = fmaxf(cosf(t * (PI * 0.5f)), 0.0f);
            float radius_scale = 0.25f + (0.75f * powf(blade_lobe, 1.5f));

            float local_angle = center_angle + (t * half_blade_span);

            vert_ptr[write_index].x = radius_x * radius_scale * cosf(local_angle);
            vert_ptr[write_index].y = radius_y * radius_scale * sinf(local_angle);
            write_index++;
        }
    }

    points.count = write_index;
    return points;
}

// Distance along a straight tooth flank to where it first crosses a circle of the given radius. The
// flank starts at `pitch_point` and runs along `direction` (unit length); the crossings are the roots
// of |pitch_point + t * direction|^2 = radius^2. Walking OUT from inside the tip circle there is one
// crossing ahead (the larger root). Walking IN from outside the root circle the line enters the
// circle at the smaller root and leaves it again on the far side at the larger one, so the nearer
// (smaller) root is the flank's root corner.
static float GearFlankDistanceToRadius(Vector2d pitch_point, Vector2d direction, float radius)
{
    // Quadratic t^2 + 2*b*t + c = 0 with b = P.d and c = |P|^2 - r^2 (c > 0: P is outside the circle).
    float b = (pitch_point.x * direction.x) + (pitch_point.y * direction.y);
    float c = (pitch_point.x * pitch_point.x) + (pitch_point.y * pitch_point.y) - (radius * radius);
    float root = sqrtf(fmaxf((b * b) - c, 0.0f));
    return c > 0.0f ? -b - root : -b + root;
}

// Create a centred gear outline: trapezoid teeth with a flat root land between them, built from
// the module proportions in geometry.h (radius_x / radius_y are the tip radius). Every tooth is
// GEAR_POINTS_PER_TOOTH (4) points, wound counter-clockwise: root (rising flank), tip, tip, root
// (falling flank). The root points of neighbouring teeth are joined by the straight root land, so
// every gap has a flat bottom. The outline is built on a unit tip circle and then scaled per axis,
// so a non-square body stretches the whole gear (pitch, root and tip together).
LArray CreateVertices_Gear(int tooth_count, float radius_x, float radius_y)
{
    const int minimum_teeth = GEAR_MIN_TEETH;
    const int points_per_tooth = GEAR_POINTS_PER_TOOTH;
    const int maximum_teeth = MAX_SHAPE_VERTICES / points_per_tooth;

    if (tooth_count < minimum_teeth || tooth_count > maximum_teeth ||
        radius_x <= 0.0f || radius_y <= 0.0f)
    {
        return MakeLArray(0, sizeof(Vector2d));
    }

    int vertex_count = tooth_count * points_per_tooth;
    LArray points = MakeLArray(vertex_count, sizeof(Vector2d));
    if (!points.items)
    {
        return points;
    }

    Vector2d *vert_ptr = (Vector2d *)points.items;
    const float tooth_step = (2.0f * PI) / (float)tooth_count;
    const float pressure_angle = GEAR_PRESSURE_ANGLE_DEGREES * (PI / 180.0f);
    // Circle radii on the unit tip circle (tip = 1). The module follows from tip = m * (teeth / 2 + addendum);
    // the pitch circle is m * teeth / 2 and the root land sits one dedendum below it.
    const float tip_radius = 1.0f;
    const float module = tip_radius / ((0.5f * (float)tooth_count) + GEAR_ADDENDUM_MODULES);
    const float pitch_radius = 0.5f * module * (float)tooth_count;
    const float root_radius = pitch_radius - (module * GEAR_DEDENDUM_MODULES);
    // Local frame of tooth 0: +x along the tooth axis, +y tangential. Tooth and gap are equal arcs on the
    // pitch circle, so the upper flank crosses it a quarter of a step from the axis (the gap's centre line
    // is half a step from it). The lower flank is the mirror image (y negated).
    const float pitch_angle = tooth_step * 0.25f;
    const Vector2d pitch_point = {pitch_radius * cosf(pitch_angle), pitch_radius * sinf(pitch_angle)};
    // The pressure angle is measured from the radial line through the pitch point: walking outwards the flank
    // turns towards the tooth axis by that angle, so the tooth narrows towards the tip.
    Vector2d outward = {cosf(pitch_angle - pressure_angle), sinf(pitch_angle - pressure_angle)};
    Vector2d inward = {-outward.x, -outward.y};
    float root_distance = GearFlankDistanceToRadius(pitch_point, inward, root_radius);
    // With few teeth (deep teeth on a small hub) the two flanks of a gap close in before the root circle.
    // Their distance from the gap's centre line shrinks linearly along the flank (both are straight lines), so
    // stop the flank where half the root land, GEAR_MIN_ROOT_LAND_MODULES / 2, is left. cross(gap, X) is the
    // signed distance of X from the gap's centre line (negative on the tooth's side).
    const Vector2d gap_axis = {cosf(tooth_step * 0.5f), sinf(tooth_step * 0.5f)};
    const float pitch_offset = (gap_axis.x * pitch_point.y) - (gap_axis.y * pitch_point.x);
    const float approach = (gap_axis.x * inward.y) - (gap_axis.y * inward.x); // Change of the offset per unit walked
    const float half_land = 0.5f * module * GEAR_MIN_ROOT_LAND_MODULES;
    // The raised land must still pass under a mating tip: it may rise no higher than the minimum-clearance circle.
    const float clearance_radius = pitch_radius - (module * (GEAR_ADDENDUM_MODULES + GEAR_MIN_CLEARANCE_MODULES));
    const float land_distance = approach > 0.0f ? (-pitch_offset - half_land) / approach : root_distance;
    if (land_distance < root_distance)
    {
        root_distance = land_distance;
        if (GearFlankDistanceToRadius(pitch_point, inward, clearance_radius) > land_distance)
        {
            // Even there the 20 degree flanks leave less than the minimum land (3, 4 teeth): steepen the flank so it
            // runs from the pitch point to the land corner on the minimum-clearance circle, half a land from the
            // gap's centre line (angle asin(half_land / r) short of it). Tooth and gap stay equal at the pitch circle.
            const float corner_angle = (tooth_step * 0.5f) - asinf(fminf(half_land / clearance_radius, 1.0f));
            const Vector2d corner = {clearance_radius * cosf(corner_angle), clearance_radius * sinf(corner_angle)};
            const Vector2d to_pitch = {pitch_point.x - corner.x, pitch_point.y - corner.y};
            const float length = sqrtf((to_pitch.x * to_pitch.x) + (to_pitch.y * to_pitch.y));
            outward = (Vector2d){to_pitch.x / length, to_pitch.y / length};
            inward = (Vector2d){-outward.x, -outward.y};
            root_distance = length;
        }
    }
    const float tip_distance = GearFlankDistanceToRadius(pitch_point, outward, tip_radius);
    const Vector2d tip_half = {pitch_point.x + (tip_distance * outward.x), pitch_point.y + (tip_distance * outward.y)};
    const Vector2d root_half = {pitch_point.x + (root_distance * inward.x), pitch_point.y + (root_distance * inward.y)};

    int write_index = 0;
    for (int tooth_index = 0; tooth_index < tooth_count; tooth_index++)
    {
        float axis_angle = (float)tooth_index * tooth_step;
        float cos_axis = cosf(axis_angle);
        float sin_axis = sinf(axis_angle);
        // Local (x along axis, y tangential) points in counter-clockwise order.
        const Vector2d local[GEAR_POINTS_PER_TOOTH] = {
            {root_half.x, -root_half.y},
            {tip_half.x, -tip_half.y},
            {tip_half.x, tip_half.y},
            {root_half.x, root_half.y}};
        for (int point_index = 0; point_index < GEAR_POINTS_PER_TOOTH; point_index++)
        {
            // Rotate onto this tooth's axis, then scale to the body's radii.
            float world_x = (local[point_index].x * cos_axis) - (local[point_index].y * sin_axis);
            float world_y = (local[point_index].x * sin_axis) + (local[point_index].y * cos_axis);
            vert_ptr[write_index++] = (Vector2d){radius_x * world_x, radius_y * world_y};
        }
    }

    points.count = write_index;
    CenterVerticesToExtents(&points);
    return points;
}

// Create a centred ellipse approximation for portal geometry using the maximum
// supported vertex count so the curved outline remains smooth for SAT and rendering.
LArray CreateVertices_Portal(Vector2d dimensions)
{
    if (dimensions.x <= 0.0f || dimensions.y <= 0.0f)
    {
        return MakeLArray(0, sizeof(Vector2d));
    }

    return CreateVertices_Symmetric(MAX_SHAPE_VERTICES,
                                    dimensions.x * 0.5f,
                                    dimensions.y * 0.5f);
}

LArray CreateVertices_Irregular(int vertice_count, float min_radius, float max_radius)
{
    if (vertice_count <= 0)
    {
        if (vertice_count < 0)
        {
            LOG_ERROR("The provided number of contact vertices, %d, is invalid. Returning an empty surface.\n", vertice_count);
        }
        return MakeLArray(0, sizeof(Vector2d));
    }
    LArray points = MakeLArray(vertice_count, sizeof(Vector2d));
    // Use the same angular scaffold as a regular polygon, then vary each
    // radius to create an irregular but ordered, star-shaped outline.
    float angle_step = (2.0f * PI) / vertice_count;
    float radius_rand;
    for (int i = 0; i < vertice_count; i++)
    {
        radius_rand = GetRandomFloat(min_radius, max_radius);
        float current_angle = i * angle_step;
        Vector2d p;
        p.x = radius_rand * cosf(current_angle);
        p.y = radius_rand * sinf(current_angle);
        LArray_Push(&points, &p);
    }
    CenterVerticesToExtents(&points);
    return points;
}
// 4----3
// |    |
// 1----2
Surface2d CreateSurface_Rectangular(Vector2d dimensions)
{
    Surface2d surf = {0};
    surf.surface_vectors = MakeLArray(4, sizeof(Vector2d));

    // Half-extents convert centre-based dimensions into corner offsets:
    // half_width = width / 2 and half_height = height / 2.
    float hx = dimensions.x / 2.0f;
    float hy = dimensions.y / 2.0f;

    // Define the 4 corners relative to a center point of (0,0)
    // Typically ordered clockwise or counter-clockwise
    Vector2d vertices[4] = {
        {-hx, -hy}, // Top-Left corner
        {hx, -hy},  // Top-Right corner
        {hx, hy},   // Bottom-Right corner
        {-hx, hy}   // Bottom-Left corner
    };

    // Push the centered vertices into the dynamic array
    for (int i = 0; i < 4; i++)
    {
        LArray_Push(&surf.surface_vectors, &vertices[i]);
    }

    return surf;
}

// Copy an authored hit-box polygon into a freshly allocated surface (the caller owns the returned array).
// An empty or invalid polygon returns an empty surface, which the Body2d builders reject.
Surface2d CreateSurface_FromPolygon(const PolygonShape *polygon)
{
    Surface2d surf = {0};
    if (!polygon || polygon->count < 3 || polygon->count > MAX_SHAPE_VERTICES)
    {
        return surf;
    }
    surf.surface_vectors = MakeLArray(polygon->count, sizeof(Vector2d));
    for (int i = 0; i < polygon->count; i++)
    {
        Vector2d vertex = polygon->vertices[i]; // LArray_Push takes a non-const pointer, so push a copy
        LArray_Push(&surf.surface_vectors, &vertex);
    }
    return surf;
}
void CalcBoxVertices(Vector2d dimensions, Vector2d anchor_position, Vector2d out_vertices[4])
{
    // A centred box has corners at centre +/- half of each dimension.
    float hx = dimensions.x / 2.0f;
    float hy = dimensions.y / 2.0f;

    // Assign each corner individually, offset by the center coordinates
    out_vertices[0] = (Vector2d){anchor_position.x - hx, anchor_position.y - hy}; // Top-Left
    out_vertices[1] = (Vector2d){anchor_position.x + hx, anchor_position.y - hy}; // Top-Right
    out_vertices[2] = (Vector2d){anchor_position.x + hx, anchor_position.y + hy}; // Bottom-Right
    out_vertices[3] = (Vector2d){anchor_position.x - hx, anchor_position.y + hy}; // Bottom-Left
}

// Computes the tight axis-aligned bounding box of a set of points.
// Returns a zero box when there are fewer than 2 points.
Matrix2x2 AABB2d_FromPoints(const Vector2d *points, int point_count)
{
    Matrix2x2 box_coords = {0};
    if (point_count < 2 || !points)
    {
        return box_coords;
    }

    // Initialise with the first point so the bounds are data-driven rather than
    // defaulting to zero (which could be an unintentional extreme).
    box_coords.col1 = points[0];
    box_coords.col2 = points[0];
    for (int i = 1; i < point_count; i++)
    {
        Vector2d p = points[i];

        if (p.x < box_coords.col1.x)
            box_coords.col1.x = p.x;
        if (p.x > box_coords.col2.x)
            box_coords.col2.x = p.x;

        if (p.y < box_coords.col1.y)
            box_coords.col1.y = p.y;
        if (p.y > box_coords.col2.y)
            box_coords.col2.y = p.y;
    }
    return box_coords;
}

// Builds the min/max representation used by the AABB helpers from an origin and size.
Matrix2x2 AABB2d_FromOriginDimensions(Vector2d origin, Vector2d dimensions)
{
    // The maximum corner is min corner + extent; this representation avoids
    // storing a separate centre or half-size for broad-phase comparisons.
    return (Matrix2x2){
        .col1 = origin,
        .col2 = VectorSum_2d(origin, dimensions)};
}

// Tests inclusive AABB overlap so boxes that only touch at an edge retain the
// broad-phase behavior used by the physics system.
bool AABB2d_Overlaps(Matrix2x2 box1, Matrix2x2 box2)
{
    // Two axis-aligned boxes overlap exactly when their intervals overlap on
    // both axes. The inclusive comparisons keep edge contact as a candidate.
    return box1.col1.x <= box2.col2.x && box1.col2.x >= box2.col1.x &&
           box1.col1.y <= box2.col2.y && box1.col2.y >= box2.col1.y;
}

// Tests whether the candidate box is fully contained by the container box.
bool AABB2d_Contains(Matrix2x2 container, Matrix2x2 box)
{
    return box.col1.x >= container.col1.x && box.col2.x <= container.col2.x &&
           box.col1.y >= container.col1.y && box.col2.y <= container.col2.y;
}

// Clips the segment running from *a to *b against the axis-aligned rectangle spanning
// [rect_min, rect_max] using the Liang-Barsky algorithm. On success the endpoints are
// mutated in place to the clipped segment and true is returned; when the segment lies
// entirely outside the rectangle false is returned and *a/*b are left untouched. This is
// pure math (no raylib), used to keep grid lines inside the game viewport pixel rect.
bool ClipSegmentToRect(Vector2d *a, Vector2d *b, Vector2d rect_min, Vector2d rect_max)
{
    // Segment direction; the clip solves for the parameter window [t0, t1] along it.
    Vector2d d = {b->x - a->x, b->y - a->y};
    float t0 = 0.0f;
    float t1 = 1.0f;

    // The four clip edges expressed as (p, q) pairs: left, right, top, bottom.
    float p[4] = {-d.x, d.x, -d.y, d.y};
    float q[4] = {a->x - rect_min.x, rect_max.x - a->x, a->y - rect_min.y, rect_max.y - a->y};

    for (int edge = 0; edge < 4; edge++)
    {
        if (p[edge] == 0.0f)
        {
            // Segment parallel to this edge: outside if it starts beyond the boundary.
            if (q[edge] < 0.0f)
            {
                return false;
            }
        }
        else
        {
            float r = q[edge] / p[edge];
            if (p[edge] < 0.0f)
            {
                // Entering the edge: tighten the window's near end.
                t0 = fmaxf(t0, r);
            }
            else
            {
                // Leaving the edge: tighten the window's far end.
                t1 = fminf(t1, r);
            }

            if (t0 > t1)
            {
                return false; // Window collapsed: segment is entirely outside the rect.
            }
        }
    }

    // Derive the clipped end before overwriting *a (new_a depends on the original *a).
    Vector2d new_b = {a->x + t1 * d.x, a->y + t1 * d.y};
    Vector2d new_a = {a->x + t0 * d.x, a->y + t0 * d.y};
    *a = new_a;
    *b = new_b;
    return true;
}

// Returns the boxed coords from a collection of vertice vectors with an offset applied to the vertices (e.g. to account for the position of the shape in world space, rather than just the local vertices)
Matrix2x2 CalcAABBCoords_Tight(Vector2d *vertices, int vertice_count, Vector2d vertice_offset)
{
    if (vertice_count < 2 || !vertices)
    {
        return (Matrix2x2){0};
    }

    // Apply the offset during the bounds scan so we avoid allocating a
    // temporary translated vertex array.
    Matrix2x2 box_coords = {0};
    box_coords.col1 = VectorSum_2d(vertice_offset, vertices[0]);
    box_coords.col2 = box_coords.col1;

    for (int i = 1; i < vertice_count; i++)
    {
        Vector2d p = VectorSum_2d(vertice_offset, vertices[i]);

        if (p.x < box_coords.col1.x)
            box_coords.col1.x = p.x;
        if (p.x > box_coords.col2.x)
            box_coords.col2.x = p.x;

        if (p.y < box_coords.col1.y)
            box_coords.col1.y = p.y;
        if (p.y > box_coords.col2.y)
            box_coords.col2.y = p.y;
    }

    return box_coords;
}

// Translates the vertices so that the minimum extreme point of the shape is at the origin (0,0)
void NormaliseVerticesToLocal(LArray *points)
{
    if (points == NULL || points->count == 0)
        return;

    Vector2d *vertices = (Vector2d *)points->items;

    float min_x = INFINITY;
    float min_y = INFINITY;

    // STEP 1: Find the absolute minimum extreme point of the shape (The AABB Min)
    for (size_t i = 0; i < points->count; i++)
    {
        if (vertices[i].x < min_x)
            min_x = vertices[i].x;
        if (vertices[i].y < min_y)
            min_y = vertices[i].y;
    }

    // STEP 2: Translate all vertices by subtracting the minimums.
    // This acts as a translation vector T = (-min_x, -min_y)
    for (size_t i = 0; i < points->count; i++)
    {
        vertices[i].x -= min_x;
        vertices[i].y -= min_y;
    }
}

void CenterVerticesToExtents(LArray *points)
{
    if (points == NULL || points->count == 0)
        return;

    Vector2d *vertices = (Vector2d *)points->items;

    float min_x = INFINITY, max_x = -INFINITY;
    float min_y = INFINITY, max_y = -INFINITY;

    // Find the true maximum and minimum bounds of the raw geometry
    for (size_t i = 0; i < points->count; i++)
    {
        if (vertices[i].x < min_x)
            min_x = vertices[i].x;
        if (vertices[i].x > max_x)
            max_x = vertices[i].x;
        if (vertices[i].y < min_y)
            min_y = vertices[i].y;
        if (vertices[i].y > max_y)
            max_y = vertices[i].y;
    }

    // Calculate the exact center point of this bounding box
    Vector2d mid_point = {
        (min_x + max_x) / 2.0f,
        (min_y + max_y) / 2.0f};

    // Shift all vertices so that the center of the bounding box is exactly (0,0)
    for (size_t i = 0; i < points->count; i++)
    {
        vertices[i].x -= mid_point.x;
        vertices[i].y -= mid_point.y;
    }
}

// Ray Casting Algorithm: PIP Test with vertice offset (to allow for testing against the actual position of the shape in world space, rather than just the local vertices)
bool IsPointInPolygon(Vector2d point, Vector2d *polygon_vertices, Vector2d vertice_offset, int vertice_count)
{
    if (vertice_count < 3)
        return false; // A polygon must have at least 3 vertices

    // Transform the test point into the polygon's local coordinate space
    Vector2d local_point = {
        point.x - vertice_offset.x,
        point.y - vertice_offset.y};

    bool inside = false;

    // Cast a horizontal ray from the point. Each edge that crosses the ray
    // toggles the inside flag; an odd crossing count means inside, while an
    // even count means outside. The x expression below is the edge's linear
    // interpolation at the test point's y coordinate.
    for (int i = 0, j = vertice_count - 1; i < vertice_count; j = i++)
    {
        if (((polygon_vertices[i].y > local_point.y) != (polygon_vertices[j].y > local_point.y)) &&
            (local_point.x < (polygon_vertices[j].x - polygon_vertices[i].x) * (local_point.y - polygon_vertices[i].y) /
                                     (polygon_vertices[j].y - polygon_vertices[i].y) +
                                 polygon_vertices[i].x))
        {
            inside = !inside;
        }
    }
    return inside;
}

Vector2d CalcGeometricCentre_FromBox(Matrix2x2 box_coords)
{
    // First check that the provided box coords have valid dimensions (i.e. col2 is greater than col1 in both axes)
    if (box_coords.col2.x < box_coords.col1.x || box_coords.col2.y < box_coords.col1.y)
    {
        LOG_WARN("Invalid box coordinates provided to GetGeometricCentre_FromBox. Returning (0,0) as default value.\n");
        return ZERO_VECTOR_2D; // Invalid box, return (0,0) as a default value
    }
    Vector2d mid = {0};
    float mid_x = (box_coords.col1.x + box_coords.col2.x) / 2;
    float mid_y = (box_coords.col1.y + box_coords.col2.y) / 2;
    mid.x = mid_x;
    mid.y = mid_y;

    return mid;
}

// Returns true if shape1 fits within shape2
// float ShapeOverlapWithShape(LArray *shape1_vertices, LArray *shape2_vertices, Vector2d shape1_vertice_offset, Vector2d shape2_vertice_offset)
// {
//     if (shape1_vertices->count < 2 && shape2_vertices->count < 2)
//     {
//         return false;
//     }
//     Vector2d *pts1 = shape1_vertices->items;
//     Vector2d *pts2 = shape2_vertices->items;

//     // Must initialise with one of the provided vertices rather than all 0s because 0 could be the largest or smallest value compared to the provided vertices
//     Matrix2x2 box1_coords = CalcAABBCoords_Tight(shape1_vertices, shape1_vertice_offset);
//     Matrix2x2 box2_coords = CalcAABBCoords_Tight(shape2_vertices, shape2_vertice_offset);

//     // Check if box1 is completely contained within box2
//     if (BoxFitsWithinBox(box1_coords, box2_coords))
//     {
//         return true;
//     }
//     return false;
// }

// Returns the Surface chunks of Shape A, including the first Shape A points lying outside Shape B, until the first point of Shape A that lies back inside Shape B.
// This gives us the vertices of the section of Shape A that is spanning outside Shape B, which we can use to calculate the area of this section and therefore how much of Shape A is spanning outside Shape B.
// LArray ShapeAVerticesInShapeB(LArray *shape1_vertices, LArray *shape2_vertices, Vector2d shape1_vertice_offset, Vector2d shape2_vertice_offset)
// {
//     if (shape1_vertices->count < 1 && shape2_vertices->count < 1)
//     {
//         return MakeLArray(0, sizeof(Vector2d));
//     }
//     Vector2d *pts1 = shape1_vertices->items;
//     Vector2d *pts2 = shape2_vertices->items;

//     Matrix2x2 box1_coords = CalcAABBCoords_Tight(shape1_vertices, shape1_vertice_offset);
//     Matrix2x2 box2_coords = CalcAABBCoords_Tight(shape2_vertices, shape2_vertice_offset);

//     // Get the segment (another box) of box A that is overlapping with box B
//     Matrix2x2 box_coords_overlap = CalcBoxOverlapWithBox(box1_coords, box2_coords);

//     // Get the dimensions to determine if the returned box is non-zero
//     Vector2d overlap_dims = (Vector2d){(box_coords_overlap.col2.x - box_coords_overlap.col1.x), (box_coords_overlap.col2.y - box_coords_overlap.col1.y)};
//     LArray shape1_vertices_in_overlap = MakeLArray(shape1_vertices->count, sizeof(Vector2d));
//     if (overlap_dims.x * overlap_dims.y > 0)
//     {
//         Vector2d box_coords_overlap_center = CalcGeometricCentre_FromBox(box_coords_overlap);
//         Surface2d box_overlap_surface = CreateSurface_Rectangular(overlap_dims, box_coords_overlap_center);
//         for (size_t i = 0; i < shape1_vertices->count; i++)
//         {
//             Vector2d shape1_point = VectorSum_2d(((Vector2d *)shape1_vertices->items)[i], shape2_vertice_offset);
//             if (IsPointInPolygon(shape1_point, (Vector2d *)box_overlap_surface.surface_vectors.items, box_coords_overlap_center, box_overlap_surface.surface_vectors.count))
//             {
//                 LArray_Push(&shape1_vertices_in_overlap, &shape1_point);
//             }
//         }
//     }

//     return shape1_vertices_in_overlap;
//     // Loop through Shape B vertices & find Shape A chunks within Shape B
//     // Surface2d shape_a_chunk = {0};
//     // bool first_before_in = false;
//     // bool first_after_out = false;
//     // for (size_t i = 0; i < shape2_vertices->count; i++)
//     // {
//     // }
// }

//----------------------------------------------------------------------------------
// Authored polygon hit-boxes (area, centroid, convex hull, clean-up)
//----------------------------------------------------------------------------------
#define POLYGON_CROSS_EPSILON 1e-6f          // Cross products at or below this count as collinear (hull and clean-up)
#define POLYGON_DUPLICATE_EPSILON 1e-5f      // Points closer than this on both axes are the same point
#define POLYGON_MIN_AREA 1e-6f               // Smaller areas are treated as zero (degenerate polygon)
#define POLYGON_CONCAVE_AREA_TOLERANCE 1e-4f // Relative input/hull area gap above which the input is not convex


// Cross product of (b - a) x (c - a): positive when a -> b -> c turns left (counter-clockwise).
static float CrossOfThree(Vector2d a, Vector2d b, Vector2d c)
{
    return ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
}

// qsort comparator ordering points by x then y (the order the monotone chain needs).
static int CompareLexicographic(const void *left, const void *right)
{
    const Vector2d *a = (const Vector2d *)left;
    const Vector2d *b = (const Vector2d *)right;
    if (a->x != b->x)
    {
        return (a->x < b->x) ? -1 : 1;
    }
    if (a->y != b->y)
    {
        return (a->y < b->y) ? -1 : 1;
    }
    return 0;
}

// Signed area by the shoelace formula: half the sum of cross(v[i], v[i+1]). The sum is taken relative to
// vertex 0 (translation does not change area) and accumulated in double to limit cancellation error.
float Polygon_SignedArea(const Vector2d *vertices, int vertex_count)
{
    if (!vertices || vertex_count < 3)
    {
        return 0.0f;
    }
    double twice_area = 0.0;
    for (int i = 1; i + 1 < vertex_count; i++)
    {
        // Triangle fan (v0, v[i], v[i+1]): each term is twice that triangle's signed area.
        twice_area += (double)CrossOfThree(vertices[0], vertices[i], vertices[i + 1]);
    }
    return (float)(twice_area * 0.5);
}

// Whether point p lies inside (or on) triangle a, b, c, for a polygon whose winding has sign winding_sign.
static bool PointInTriangleWithWinding(Vector2d p, Vector2d a, Vector2d b, Vector2d c, float winding_sign)
{
    const float epsilon = 0.000001f;
    return (CrossOfThree(a, b, p) * winding_sign >= -epsilon) && (CrossOfThree(b, c, p) * winding_sign >= -epsilon) &&
           (CrossOfThree(c, a, p) * winding_sign >= -epsilon);
}

// Ear clipping: repeatedly cut off a corner ("ear") that turns with the polygon's winding and holds no other vertex,
// until three vertices remain. O(n^3) in the worst case, which is fine for MAX_SHAPE_VERTICES.
int Polygon_Triangulate(const Vector2d *vertices, int vertex_count, int *out_indices)
{
    const float epsilon = 0.000001f;
    if (!vertices || !out_indices || vertex_count < 3 || vertex_count > MAX_SHAPE_VERTICES)
    {
        return 0;
    }

    // The signed area gives the winding, so the convex-corner test works for either vertex order.
    float signed_area = Polygon_SignedArea(vertices, vertex_count);
    if (fabsf(signed_area) <= epsilon)
    {
        return 0;
    }
    float winding_sign = signed_area > 0.0f ? 1.0f : -1.0f;

    // Indices of the vertices not yet cut away, in polygon order.
    int remaining[MAX_SHAPE_VERTICES];
    for (int i = 0; i < vertex_count; i++)
    {
        remaining[i] = i;
    }

    int triangle_count = 0;
    int remaining_count = vertex_count;
    int iterations_left = vertex_count * vertex_count;
    while (remaining_count > 3 && iterations_left-- > 0)
    {
        bool ear_found = false;
        for (int position = 0; position < remaining_count; position++)
        {
            int previous = remaining[(position + remaining_count - 1) % remaining_count];
            int current = remaining[position];
            int next = remaining[(position + 1) % remaining_count];

            // An ear must turn with the winding: a reflex corner would spill outside the outline.
            if (CrossOfThree(vertices[previous], vertices[current], vertices[next]) * winding_sign <= epsilon)
            {
                continue;
            }
            // ...and must hold no other remaining vertex, or its triangle would overlap the rest of a concave shape.
            bool holds_vertex = false;
            for (int test = 0; test < remaining_count && !holds_vertex; test++)
            {
                int index = remaining[test];
                holds_vertex = index != previous && index != current && index != next &&
                               PointInTriangleWithWinding(vertices[index], vertices[previous], vertices[current],
                                                          vertices[next], winding_sign);
            }
            if (holds_vertex)
            {
                continue;
            }

            out_indices[(triangle_count * 3) + 0] = previous;
            out_indices[(triangle_count * 3) + 1] = current;
            out_indices[(triangle_count * 3) + 2] = next;
            triangle_count++;
            for (int shift = position; shift < remaining_count - 1; shift++)
            {
                remaining[shift] = remaining[shift + 1];
            }
            remaining_count--;
            ear_found = true;
            break;
        }
        if (!ear_found)
        {
            return triangle_count; // A self-crossing outline has no valid ear: stop rather than escape its boundary.
        }
    }

    if (remaining_count == 3)
    {
        out_indices[(triangle_count * 3) + 0] = remaining[0];
        out_indices[(triangle_count * 3) + 1] = remaining[1];
        out_indices[(triangle_count * 3) + 2] = remaining[2];
        triangle_count++;
    }
    return triangle_count;
}

// Convex when no corner turns against the first corner that turns at all (collinear corners are skipped).
bool Polygon_IsConvex(const Vector2d *vertices, int vertex_count)
{
    const float epsilon = 0.000001f;
    if (!vertices || vertex_count < 3)
    {
        return false;
    }
    float turn_sign = 0.0f;
    for (int i = 0; i < vertex_count; i++)
    {
        float cross = CrossOfThree(vertices[i], vertices[(i + 1) % vertex_count], vertices[(i + 2) % vertex_count]);
        if (fabsf(cross) <= epsilon)
        {
            continue;
        }
        float sign = cross > 0.0f ? 1.0f : -1.0f;
        if (turn_sign == 0.0f)
        {
            turn_sign = sign;
        }
        else if (sign != turn_sign)
        {
            return false;
        }
    }
    return true;
}
// Try to join two convex pieces (vertex-index rings wound the same way) along an edge they share. Edges run opposite
// ways in the two rings, so ring a's edge a[i] -> a[i+1] is ring b's edge b[j] -> b[j+1] with b[j] == a[i+1] and
// b[j+1] == a[i]. The union is a[i+1] .. a[i] (all of a, starting after the shared edge) followed by b[j+2] .. b[j-1]
// (b without the two shared corners). Returns true and writes the union when it is convex.
static bool TryMergeRings(const Vector2d *vertices, const int *ring_a, int count_a, const int *ring_b, int count_b,
                          int *out_ring, int *out_count)
{
    for (int i = 0; i < count_a; i++)
    {
        int a_from = ring_a[i];
        int a_to = ring_a[(i + 1) % count_a];
        for (int j = 0; j < count_b; j++)
        {
            if (ring_b[j] != a_to || ring_b[(j + 1) % count_b] != a_from)
            {
                continue;
            }
            int merged_count = 0;
            for (int k = 1; k <= count_a; k++)
            {
                out_ring[merged_count++] = ring_a[(i + k) % count_a];
            }
            for (int k = 2; k < count_b; k++)
            {
                out_ring[merged_count++] = ring_b[(j + k) % count_b];
            }
            Vector2d points[MAX_SHAPE_VERTICES];
            for (int k = 0; k < merged_count; k++)
            {
                points[k] = vertices[out_ring[k]];
            }
            if (!Polygon_IsConvex(points, merged_count))
            {
                return false;
            }
            *out_count = merged_count;
            return true;
        }
    }
    return false;
}
// Triangulate, then merge neighbouring triangles greedily while the union stays convex (Hertel-Mehlhorn).
static int HertelMehlhornDecompose(const Vector2d *vertices, int vertex_count, int max_pieces, int *out_piece_sizes,
                                   int *out_indices)
{
    if (!vertices || !out_piece_sizes || !out_indices || max_pieces < 1 || vertex_count < 3 ||
        vertex_count > MAX_SHAPE_VERTICES)
    {
        return 0;
    }
    int triangles[3 * MAX_SHAPE_VERTICES];
    int triangle_count = Polygon_Triangulate(vertices, vertex_count, triangles);
    if (triangle_count != vertex_count - 2)
    {
        return 0; // Zero area or a malformed outline: the triangles do not cover the polygon
    }
    // Every piece starts as one triangle; rings[k] lists the corner indices of piece k.
    int rings[MAX_SHAPE_VERTICES][MAX_SHAPE_VERTICES];
    int ring_sizes[MAX_SHAPE_VERTICES];
    bool alive[MAX_SHAPE_VERTICES];
    for (int k = 0; k < triangle_count; k++)
    {
        rings[k][0] = triangles[(k * 3) + 0];
        rings[k][1] = triangles[(k * 3) + 1];
        rings[k][2] = triangles[(k * 3) + 2];
        ring_sizes[k] = 3;
        alive[k] = true;
    }
    int piece_count = triangle_count;
    bool merged_any = true;
    while (merged_any)
    {
        merged_any = false;
        for (int a = 0; a < triangle_count && !merged_any; a++)
        {
            for (int b = a + 1; b < triangle_count && alive[a] && !merged_any; b++)
            {
                int merged_ring[MAX_SHAPE_VERTICES];
                int merged_count = 0;
                if (!alive[b] ||
                    !TryMergeRings(vertices, rings[a], ring_sizes[a], rings[b], ring_sizes[b], merged_ring, &merged_count))
                {
                    continue;
                }
                memcpy(rings[a], merged_ring, (size_t)merged_count * sizeof(int));
                ring_sizes[a] = merged_count;
                alive[b] = false;
                piece_count--;
                merged_any = true;
            }
        }
    }
    if (piece_count > max_pieces)
    {
        return 0;
    }
    // Flatten the surviving rings into the caller's arrays.
    int piece_index = 0;
    int write_index = 0;
    for (int k = 0; k < triangle_count; k++)
    {
        if (!alive[k])
        {
            continue;
        }
        out_piece_sizes[piece_index++] = ring_sizes[k];
        memcpy(&out_indices[write_index], rings[k], (size_t)ring_sizes[k] * sizeof(int));
        write_index += ring_sizes[k];
    }
    return piece_count;
}
// Whether the corners ring[first .. last] (positions in the ring, wrapping, at least three) form a convex piece wound
// with the polygon (winding_sign) that no other ring corner lies in or on. A convex piece cut off along its chord
// ring[last] -> ring[first] whose other sides are outline edges is then a valid cut: an outline edge crossing the chord
// would have to end inside the piece (it cannot cross the piece's outline sides), and no corner lies there.
static bool IsConvexChainCut(const Vector2d *vertices, const int *ring, int ring_count, int first, int last,
                             float winding_sign)
{
    Vector2d piece[MAX_SHAPE_VERTICES];
    int piece_count = 0;
    for (int position = first;; position = (position + 1) % ring_count)
    {
        piece[piece_count++] = vertices[ring[position]];
        if (position == last)
        {
            break;
        }
    }
    if (piece_count < 3 || piece_count >= ring_count || !Polygon_IsConvex(piece, piece_count) ||
        Polygon_SignedArea(piece, piece_count) * winding_sign <= 0.0f)
    {
        return false;
    }
    // Every other remaining corner must be strictly outside: on the piece's left of every side (for its winding),
    // with a small tolerance so a corner touching the chord also blocks the cut.
    const float epsilon = 0.000001f;
    for (int position = (last + 1) % ring_count; position != first; position = (position + 1) % ring_count)
    {
        const Vector2d p = vertices[ring[position]];
        bool inside = true;
        for (int k = 0; k < piece_count && inside; k++)
        {
            inside = CrossOfThree(piece[k], piece[(k + 1) % piece_count], p) * winding_sign >= -epsilon;
        }
        if (inside)
        {
            return false;
        }
    }
    return true;
}
// Chain-cut decomposition. A toothed or lobed outline (a gear, a rotor, a cross) is a convex core with convex bumps
// on it; each bump is the run of convex corners between two neighbouring reflex corners. Repeatedly cut off the first
// such run (with its two reflex ends) that forms a convex piece holding no other corner (IsConvexChainCut), which can
// turn the reflex ends convex in what is left; stop when the remainder is convex (one more piece) or no run can be cut,
// when Hertel-Mehlhorn finishes the remainder. Exact like Hertel-Mehlhorn (every cut is an interior diagonal), and it
// finds the core + one piece per bump that the greedy triangle merge misses. Same contract as Polygon_ConvexDecompose.
static int ChainCutDecompose(const Vector2d *vertices, int vertex_count, int max_pieces, int *out_piece_sizes,
                             int *out_indices)
{
    const float epsilon = 0.000001f;
    const float signed_area = Polygon_SignedArea(vertices, vertex_count);
    if (fabsf(signed_area) <= epsilon)
    {
        return 0;
    }
    const float winding_sign = signed_area > 0.0f ? 1.0f : -1.0f;
    // The remaining polygon, as indices into vertices in outline order.
    int ring[MAX_SHAPE_VERTICES];
    int ring_count = vertex_count;
    for (int i = 0; i < vertex_count; i++)
    {
        ring[i] = i;
    }
    int piece_count = 0;
    int write_index = 0;
    bool cut_any = true;
    while (cut_any)
    {
        cut_any = false;
        // Reflex corners of the remainder: they turn against the winding (collinear corners are not reflex).
        int reflex[MAX_SHAPE_VERTICES];
        int reflex_count = 0;
        for (int position = 0; position < ring_count; position++)
        {
            const Vector2d previous = vertices[ring[(position + ring_count - 1) % ring_count]];
            const Vector2d next = vertices[ring[(position + 1) % ring_count]];
            if (CrossOfThree(previous, vertices[ring[position]], next) * winding_sign < -epsilon)
            {
                reflex[reflex_count++] = position;
            }
        }
        if (reflex_count == 0)
        {
            break; // Convex: the remainder is the last piece
        }
        // Try each run from a reflex corner to the next one round the ring; a run needs a corner between its ends.
        for (int r = 0; r < reflex_count && !cut_any; r++)
        {
            const int first = reflex[r];
            const int last = reflex[(r + 1) % reflex_count];
            const int span = (last - first + ring_count) % ring_count; // Edges in the run (0 when one reflex corner)
            if (span < 2 || !IsConvexChainCut(vertices, ring, ring_count, first, last, winding_sign))
            {
                continue;
            }
            if (piece_count >= max_pieces)
            {
                return 0;
            }
            // Emit the run as a piece, then drop its inner corners from the ring (its ends stay, joined by the chord).
            for (int k = 0; k <= span; k++)
            {
                out_indices[write_index++] = ring[(first + k) % ring_count];
            }
            out_piece_sizes[piece_count++] = span + 1;
            int kept[MAX_SHAPE_VERTICES];
            int kept_count = 0;
            for (int k = 0; k < ring_count; k++)
            {
                const int offset = (k - first + ring_count) % ring_count; // Position relative to the run's start
                if (offset == 0 || offset >= span)
                {
                    kept[kept_count++] = ring[k];
                }
            }
            memcpy(ring, kept, (size_t)kept_count * sizeof(int));
            ring_count = kept_count;
            cut_any = true;
        }
    }
    // Finish the remainder: Hertel-Mehlhorn over its corners (one piece when it is convex), indices mapped back.
    Vector2d remainder[MAX_SHAPE_VERTICES];
    for (int k = 0; k < ring_count; k++)
    {
        remainder[k] = vertices[ring[k]];
    }
    int rest_sizes[MAX_SHAPE_VERTICES];
    int rest_indices[3 * MAX_SHAPE_VERTICES];
    const int rest_count = HertelMehlhornDecompose(remainder, ring_count, max_pieces - piece_count, rest_sizes,
                                                   rest_indices);
    if (rest_count == 0)
    {
        return 0; // Over the piece cap (or a malformed remainder)
    }
    int read_index = 0;
    for (int piece = 0; piece < rest_count; piece++)
    {
        for (int k = 0; k < rest_sizes[piece]; k++)
        {
            out_indices[write_index++] = ring[rest_indices[read_index++]];
        }
        out_piece_sizes[piece_count++] = rest_sizes[piece];
    }
    return piece_count;
}
// Exact convex decomposition: both Hertel-Mehlhorn and the chain cut, keeping the one with fewer pieces (a tie keeps
// Hertel-Mehlhorn, so outlines it already splits well, an L, U or C, are unchanged).
int Polygon_ConvexDecompose(const Vector2d *vertices, int vertex_count, int max_pieces, int *out_piece_sizes,
                            int *out_indices)
{
    if (!vertices || !out_piece_sizes || !out_indices || max_pieces < 1 || vertex_count < 3 ||
        vertex_count > MAX_SHAPE_VERTICES)
    {
        return 0;
    }
    // Any decomposition by diagonals has at most vertex_count - 2 pieces and vertex_count + 2 * (pieces - 1) corners,
    // so these buffers hold either result without the caller's capacities.
    int chain_sizes[MAX_SHAPE_VERTICES];
    int chain_indices[3 * MAX_SHAPE_VERTICES];
    const int cap = max_pieces < MAX_SHAPE_VERTICES ? max_pieces : MAX_SHAPE_VERTICES;
    const int chain_count = ChainCutDecompose(vertices, vertex_count, cap, chain_sizes, chain_indices);
    const int exact_count = HertelMehlhornDecompose(vertices, vertex_count, max_pieces, out_piece_sizes, out_indices);
    if (chain_count > 0 && (exact_count == 0 || chain_count < exact_count))
    {
        int total = 0;
        for (int piece = 0; piece < chain_count; piece++)
        {
            out_piece_sizes[piece] = chain_sizes[piece];
            total += chain_sizes[piece];
        }
        memcpy(out_indices, chain_indices, (size_t)total * sizeof(int));
        return chain_count;
    }
    return exact_count;
}
// Whether the wedges start .. start + length - 1 (ring positions, wrapping) fit in one convex piece: the convex hull of
// the centre and the run's corners adds at most POLYGON_WEDGE_OVERFILL of the run's own area (or the larger
// POLYGON_WEDGE_SLIVER_OVERFILL when the run's first or last wedge is a sliver). A union that is already convex has a
// hull equal to itself, so it always fits. rel holds the corners about the centre, counter-clockwise.
// Writes the hull (counter-clockwise, about the centre) when out_hull is not NULL. Returns the hull's point count, or
// 0 when the run does not fit.
static int WedgeRunHull(const Vector2d *rel, const float *wedge_areas, int count, int start, int length,
                        Vector2d *out_hull)
{
    // The centre plus length + 1 corners (the run's two end corners are shared with the neighbouring wedges).
    Vector2d points[MAX_SHAPE_VERTICES];
    int point_count = 0;
    points[point_count++] = ZERO_VECTOR_2D;
    double region_area = 0.0;
    for (int k = 0; k < length; k++)
    {
        region_area += (double)wedge_areas[(start + k) % count];
        points[point_count++] = rel[(start + k) % count];
    }
    points[point_count++] = rel[(start + length) % count];
    Vector2d hull[MAX_SHAPE_VERTICES];
    int hull_count = ConvexHull_2d(points, point_count, hull);
    if (hull_count < 3)
    {
        return 0;
    }
    // A single wedge is a triangle: always exact, whatever float rounding says about its hull. A longer run fits within
    // the overfill tolerance, the larger one when an end wedge is a sliver of the rest.
    if (length > 1)
    {
        const double first_area = (double)wedge_areas[start % count];
        const double last_area = (double)wedge_areas[(start + length - 1) % count];
        const bool has_sliver = first_area <= (double)POLYGON_WEDGE_SLIVER_AREA * (region_area - first_area) ||
                                last_area <= (double)POLYGON_WEDGE_SLIVER_AREA * (region_area - last_area);
        const double tolerance = has_sliver ? POLYGON_WEDGE_SLIVER_OVERFILL : POLYGON_WEDGE_OVERFILL;
        if ((double)Polygon_SignedArea(hull, hull_count) > region_area * (1.0 + tolerance))
        {
            return 0;
        }
    }
    if (out_hull)
    {
        memcpy(out_hull, hull, (size_t)hull_count * sizeof(Vector2d));
    }
    return hull_count;
}
// Centre-wedge decomposition. The outline must be star-shaped from the centre: every edge seen counter-clockwise from
// it, so (centre, edge) is a wedge that overlaps no other wedge and the wedges tile the polygon. Neighbouring wedges
// then merge into one piece while the piece's convex hull adds at most POLYGON_WEDGE_OVERFILL area. The wedge ring has
// no natural start, so the greedy run lengths are measured from every start and the start with the fewest pieces wins.
int Polygon_ConvexDecomposeFromCentre(const Vector2d *vertices, int vertex_count, Vector2d centre, int max_pieces,
                                      int *out_piece_sizes, int *out_indices)
{
    if (!vertices || !out_piece_sizes || !out_indices || max_pieces < 1 || vertex_count < 3 ||
        vertex_count > MAX_SHAPE_VERTICES)
    {
        return 0;
    }
    float signed_area = Polygon_SignedArea(vertices, vertex_count);
    if (fabsf(signed_area) <= POLYGON_MIN_AREA)
    {
        return 0;
    }
    // Walk the outline counter-clockwise whatever its own winding: order[k] is the k-th corner's index.
    int order[MAX_SHAPE_VERTICES];
    Vector2d rel[MAX_SHAPE_VERTICES];
    for (int k = 0; k < vertex_count; k++)
    {
        order[k] = signed_area > 0.0f ? k : vertex_count - 1 - k;
        rel[k] = VectorDiff_2d(vertices[order[k]], centre);
    }
    // Each wedge (centre, corner k, corner k + 1) must turn counter-clockwise with some area, or the centre sees that
    // edge from behind (or edge-on) and the outline is not star-shaped from it.
    float wedge_areas[MAX_SHAPE_VERTICES];
    for (int k = 0; k < vertex_count; k++)
    {
        const Vector2d next = rel[(k + 1) % vertex_count];
        wedge_areas[k] = 0.5f * ((rel[k].x * next.y) - (rel[k].y * next.x));
        if (wedge_areas[k] <= POLYGON_MIN_AREA)
        {
            return 0;
        }
    }
    // How many wedges the greedy run from each start takes. A hull needs the centre plus the run's corners, within
    // MAX_SHAPE_VERTICES points, and a whole-ring run would just be the outline's own hull (a convex outline is one
    // piece without this function), so the run is capped one short of the ring.
    const int longest_run = vertex_count - 1 < MAX_SHAPE_VERTICES - 2 ? vertex_count - 1 : MAX_SHAPE_VERTICES - 2;
    int run_lengths[MAX_SHAPE_VERTICES];
    for (int start = 0; start < vertex_count; start++)
    {
        int length = 1;
        while (length < longest_run && WedgeRunHull(rel, wedge_areas, vertex_count, start, length + 1, NULL) > 0)
        {
            length++;
        }
        run_lengths[start] = length;
    }
    // Walk each start's pieces round the ring (the last run is clipped at the ring's end) and keep the fewest.
    int best_start = 0;
    int best_count = vertex_count + 1;
    for (int start = 0; start < vertex_count; start++)
    {
        int covered = 0;
        int count = 0;
        while (covered < vertex_count && count < best_count)
        {
            covered += run_lengths[(start + covered) % vertex_count];
            count++;
        }
        if (count < best_count)
        {
            best_count = count;
            best_start = start;
        }
    }
    if (best_count > max_pieces)
    {
        return 0;
    }
    // Write the winning start's pieces. A hull corner is the centre or one of the outline's corners (the hull only
    // copies its input points, so an exact comparison finds which).
    int covered = 0;
    int piece_count = 0;
    int write_index = 0;
    while (covered < vertex_count)
    {
        int length = run_lengths[(best_start + covered) % vertex_count];
        if (length > vertex_count - covered)
        {
            length = vertex_count - covered; // The last run is clipped; a shorter run's hull overfills no more in practice
        }
        Vector2d hull[MAX_SHAPE_VERTICES];
        int hull_count = WedgeRunHull(rel, wedge_areas, vertex_count, (best_start + covered) % vertex_count, length, hull);
        if (hull_count < 3)
        {
            return 0; // Cannot happen: a clipped run of a fitting run still has area; refuse rather than write a bad piece
        }
        out_piece_sizes[piece_count++] = hull_count;
        for (int h = 0; h < hull_count; h++)
        {
            int index = POLYGON_CENTRE_INDEX;
            for (int k = 0; k <= length; k++)
            {
                const int ring = (best_start + covered + k) % vertex_count;
                if (rel[ring].x == hull[h].x && rel[ring].y == hull[h].y)
                {
                    index = order[ring];
                    break;
                }
            }
            out_indices[write_index++] = index;
        }
        covered += length;
    }
    return piece_count;
}
// Area centroid: each fan triangle (v0, v[i], v[i+1]) has centroid (v0 + v[i] + v[i+1]) / 3 and weight equal to its
// signed area, so the polygon centroid is the area-weighted mean (exact for any simple polygon, convex or not).
Vector2d Polygon_AreaCentroid(const Vector2d *vertices, int vertex_count)
{
    Vector2d centroid = {0.0f, 0.0f};
    if (!vertices || vertex_count < 3)
    {
        return centroid;
    }
    double weighted_x = 0.0;
    double weighted_y = 0.0;
    double twice_area = 0.0;
    for (int i = 1; i + 1 < vertex_count; i++)
    {
        const double triangle_twice_area = (double)CrossOfThree(vertices[0], vertices[i], vertices[i + 1]);
        weighted_x += triangle_twice_area * ((double)vertices[0].x + vertices[i].x + vertices[i + 1].x);
        weighted_y += triangle_twice_area * ((double)vertices[0].y + vertices[i].y + vertices[i + 1].y);
        twice_area += triangle_twice_area;
    }
    if (fabs(twice_area) <= (double)POLYGON_MIN_AREA)
    {
        return centroid;
    }
    // Sum(2A_i * (sum of 3 vertices)) / (3 * Sum(2A_i)) is the weighted mean of the triangle centroids.
    centroid.x = (float)(weighted_x / (3.0 * twice_area));
    centroid.y = (float)(weighted_y / (3.0 * twice_area));
    return centroid;
}

// Convex hull by Andrew's monotone chain: sort the points by x then y, sweep left to right building the lower
// hull and right to left building the upper hull, popping the last point whenever it would make a clockwise
// or collinear turn. The result winds counter-clockwise and contains no duplicate or collinear points.
// ConvexHull_2d and ConvexHull_2dWith share this one implementation; they differ only in the point limit and the
// two tolerances (see geometry.h). Input is already validated by the callers.
static int ConvexHullChain(const Vector2d *points, int point_count, float cross_epsilon, float duplicate_epsilon,
                           Vector2d *out_hull)
{
    Vector2d sorted[CONVEX_HULL_MAX_POINTS];
    memcpy(sorted, points, (size_t)point_count * sizeof(Vector2d));
    qsort(sorted, (size_t)point_count, sizeof(Vector2d), CompareLexicographic);
    // Drop duplicates (equal points are adjacent after sorting). Compacts in place.
    int unique_count = 0;
    for (int i = 0; i < point_count; i++)
    {
        if (unique_count == 0 ||
            fabsf(sorted[i].x - sorted[unique_count - 1].x) > duplicate_epsilon ||
            fabsf(sorted[i].y - sorted[unique_count - 1].y) > duplicate_epsilon)
        {
            sorted[unique_count++] = sorted[i];
        }
    }
    if (unique_count < 3)
    {
        // One or two distinct points are their own hull.
        memcpy(out_hull, sorted, (size_t)unique_count * sizeof(Vector2d));
        return unique_count;
    }
    Vector2d chain[2 * CONVEX_HULL_MAX_POINTS]; // Lower + upper halves share one array
    int chain_count = 0;
    // Lower hull, left to right.
    for (int i = 0; i < unique_count; i++)
    {
        while (chain_count >= 2 &&
               CrossOfThree(chain[chain_count - 2], chain[chain_count - 1], sorted[i]) <= cross_epsilon)
        {
            chain_count--;
        }
        chain[chain_count++] = sorted[i];
    }
    // Upper hull, right to left. The lower hull's points are protected by the lower bound on the pop loop.
    const int lower_count = chain_count + 1;
    for (int i = unique_count - 2; i >= 0; i--)
    {
        while (chain_count >= lower_count &&
               CrossOfThree(chain[chain_count - 2], chain[chain_count - 1], sorted[i]) <= cross_epsilon)
        {
            chain_count--;
        }
        chain[chain_count++] = sorted[i];
    }
    chain_count--; // The last point repeats the first
    memcpy(out_hull, chain, (size_t)chain_count * sizeof(Vector2d));
    return chain_count;
}

// The hit-box hull: up to MAX_SHAPE_VERTICES points, the polygon tolerances, 1 or 2 points returned for degenerate input.
int ConvexHull_2d(const Vector2d *points, int point_count, Vector2d *out_hull)
{
    if (!points || !out_hull || point_count < 1 || point_count > MAX_SHAPE_VERTICES)
    {
        return 0;
    }
    return ConvexHullChain(points, point_count, POLYGON_CROSS_EPSILON, POLYGON_DUPLICATE_EPSILON, out_hull);
}

// The caller-tuned hull: up to CONVEX_HULL_MAX_POINTS points, returns 0 unless the hull has at least 3 corners.
int ConvexHull_2dWith(const Vector2d *points, int point_count, float cross_epsilon, float duplicate_epsilon,
                      Vector2d *out_hull)
{
    if (!points || !out_hull || point_count < 3 || point_count > CONVEX_HULL_MAX_POINTS)
    {
        return 0;
    }
    const int corners = ConvexHullChain(points, point_count, cross_epsilon, duplicate_epsilon, out_hull);
    return (corners >= 3) ? corners : 0;
}

// Area integrals of a counter-clockwise polygon about the origin: each edge forms a triangle with the origin of signed
// area cross / 2, and the closed forms below integrate 1, x, y, x^2, y^2 and x y over it (exact for any simple polygon).
PolygonMoments Polygon_Moments(const Vector2d *vertices, int vertex_count)
{
    PolygonMoments m = {0};
    for (int i = 0; i < vertex_count; i++)
    {
        const Vector2d a = vertices[i];
        const Vector2d b = vertices[(i + 1) % vertex_count]; // Wraps to close the polygon
        const float cross = (a.x * b.y) - (b.x * a.y);
        m.area += cross * 0.5f;
        m.first_x += (a.x + b.x) * cross / 6.0f;
        m.first_y += (a.y + b.y) * cross / 6.0f;
        m.sum_x2 += ((a.x * a.x) + (a.x * b.x) + (b.x * b.x)) * cross / 12.0f;
        m.sum_y2 += ((a.y * a.y) + (a.y * b.y) + (b.y * b.y)) * cross / 12.0f;
        m.sum_xy += ((a.x * b.y) + (2.0f * a.x * a.y) + (2.0f * b.x * b.y) + (b.x * a.y)) * cross / 24.0f;
    }
    return m;
}

// Build a clean, centred, convex, counter-clockwise hit-box from authored points (see geometry.h).
bool Polygon_BuildHitbox(const Vector2d *points, int point_count, PolygonShape *out_shape, bool *out_was_concave)
{
    if (!points || !out_shape || point_count < 3 || point_count > MAX_SHAPE_VERTICES)
    {
        return false;
    }
    for (int i = 0; i < point_count; i++)
    {
        if (!isfinite(points[i].x) || !isfinite(points[i].y))
        {
            return false;
        }
    }
    // SAT needs convex shapes, so always take the hull. It also winds CCW and removes duplicates/collinear points.
    Vector2d hull[MAX_SHAPE_VERTICES];
    const int hull_count = ConvexHull_2d(points, point_count, hull);
    const float hull_area = Polygon_SignedArea(hull, hull_count);
    if (hull_count < 3 || !(hull_area > POLYGON_MIN_AREA))
    {
        return false; // Fewer than 3 distinct points, or all collinear (zero area)
    }
    // The input was already convex only if the hull encloses the same area (a concave or self-crossing
    // outline has a smaller signed area than its hull).
    const float input_area = fabsf(Polygon_SignedArea(points, point_count));
    if (out_was_concave)
    {
        *out_was_concave = fabsf(hull_area - input_area) > (POLYGON_CONCAVE_AREA_TOLERANCE * hull_area);
    }
    // Re-centre on the area centroid so the anchor is the centre of mass (rotation and inertia are then correct).
    const Vector2d centroid = Polygon_AreaCentroid(hull, hull_count);
    if (!isfinite(centroid.x) || !isfinite(centroid.y))
    {
        return false;
    }
    PolygonShape shape = {0};
    shape.count = hull_count;
    for (int i = 0; i < hull_count; i++)
    {
        shape.vertices[i] = (Vector2d){hull[i].x - centroid.x, hull[i].y - centroid.y};
    }
    shape.centroid_shift = centroid;
    *out_shape = shape;
    return true;
}

// Size of the polygon's local bounding box (max - min per axis), or zero for an empty polygon.
Vector2d PolygonShape_Size(const PolygonShape *shape)
{
    if (!shape || shape->count < 2)
    {
        return (Vector2d){0.0f, 0.0f};
    }
    const Matrix2x2 bounds = AABB2d_FromPoints(shape->vertices, shape->count);
    return (Vector2d){bounds.col2.x - bounds.col1.x, bounds.col2.y - bounds.col1.y};
}
