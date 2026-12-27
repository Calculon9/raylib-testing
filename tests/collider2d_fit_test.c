// 2D collider fit check: Collider2d_FitToOutline's piece counts and coverage for rotors, gears and ordinary shapes.
//   - Rotor 2..10 blades: one hub piece plus one piece per blade (the exact chain cut), each convex, nothing of the
//     outline missed and no overfill, every outline point inside some piece.
//   - Gear outline 3..16 teeth (trapezoid teeth, flat root lands): counter-clockwise, simple, tooth = gap at the pitch\r\n//     circle, 20 degree flanks, root land and clearance; its fit is a hub plus one piece per tooth (teeth + 1) under the
//     16 piece cap (3..15 teeth); 16 teeth (17 pieces) get the convex hull.
//   - Convex outlines stay one piece; concave outlines the centre cannot see all of (an L, a U, a C) give exactly the
//     Hertel-Mehlhorn result.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_collider2d_fit; see tools/run_tests.ps1).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "persistence/collider2d_json.h"
#include "physics/collider2d.h"
static int s_failures = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                                             \
            s_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)
// Same as CHECK, naming the case that failed.
#define CHECK_CASE(cond, label, number)                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            printf("FAIL line %d: %s (%s %d)\n", __LINE__, #cond, label, number);                                      \
            s_failures++;                                                                                              \
        }                                                                                                              \
    } while (0)
//----------------------------------------------------------------------------------
// Scene writer stand-ins: collider2d_json.c's scene writer calls these three (scene_io.c, which needs the whole game);
// here they append to one text buffer, numbers as 9 significant digits (exact for a float), as the scene writer does.
//----------------------------------------------------------------------------------
static char s_scene_text[1 << 16];
static size_t s_scene_length = 0;
// Append formatted text to the scene buffer.
void SceneWrite_Printf(SceneWriteCtx *ctx, const char *fmt, ...)
{
    (void)ctx;
    va_list args;
    va_start(args, fmt);
    const int written = vsnprintf(&s_scene_text[s_scene_length], sizeof s_scene_text - s_scene_length, fmt, args);
    va_end(args);
    s_scene_length += written > 0 ? (size_t)written : 0;
}
// A float in its exact 9-digit text.
void SceneWrite_Float(SceneWriteCtx *ctx, float value)
{
    SceneWrite_Printf(ctx, "%.9g", (double)value);
}
// [x,y] in exact 9-digit text.
void SceneWrite_Vec2(SceneWriteCtx *ctx, Vector2d value)
{
    SceneWrite_Printf(ctx, "[%.9g,%.9g]", (double)value.x, (double)value.y);
}// Whether p lies in (or on) the convex counter-clockwise polygon.
static bool InConvex(const Vector2d *polygon, int count, Vector2d p, float slack)
{
    for (int i = 0; i < count; i++)
    {
        const Vector2d a = polygon[i];
        const Vector2d b = polygon[(i + 1) % count];
        if (((b.x - a.x) * (p.y - a.y)) - ((b.y - a.y) * (p.x - a.x)) < -slack)
        {
            return false;
        }
    }
    return true;
}
// Whether p lies inside the simple polygon (even-odd ray cast along +x).
static bool InOutline(const Vector2d *outline, int count, Vector2d p)
{
    bool inside = false;
    for (int i = 0, j = count - 1; i < count; j = i++)
    {
        if ((outline[i].y > p.y) != (outline[j].y > p.y) &&
            p.x < ((outline[j].x - outline[i].x) * (p.y - outline[i].y) / (outline[j].y - outline[i].y)) + outline[i].x)
        {
            inside = !inside;
        }
    }
    return inside;
}
// Whether p is inside any piece of the collider.
static bool InAnyPiece(const Collider2d *collider, Vector2d p, float slack)
{
    for (int k = 0; k < collider->piece_count; k++)
    {
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        const int count = Collider2d_PiecePolygon(collider, k, corners, COLLIDER2D_MAX_PIECE_POINTS);
        if (count >= 3 && InConvex(corners, count, p, slack))
        {
            return true;
        }
    }
    return false;
}
// Coverage of one fit, from a sample grid over the outline's bounds.
typedef struct Coverage
{
    float outline_area;  // The outline's own area (shoelace)
    float union_area;    // Area of the pieces' union (sampled)
    float missed_area;   // Outline area no piece covers (sampled)
    float overfill_area; // Piece area outside the outline (sampled)
} Coverage;
// Sample the fit on a grid: a cell counts for the union when a piece holds its centre.
static Coverage MeasureCoverage(const Collider2d *collider, const Vector2d *outline, int count)
{
    Vector2d low = outline[0], high = outline[0];
    for (int i = 1; i < count; i++)
    {
        low = (Vector2d){fminf(low.x, outline[i].x), fminf(low.y, outline[i].y)};
        high = (Vector2d){fmaxf(high.x, outline[i].x), fmaxf(high.y, outline[i].y)};
    }
    const int cells = 600;
    const float cell_w = (high.x - low.x) / (float)cells;
    const float cell_h = (high.y - low.y) / (float)cells;
    Coverage coverage = {.outline_area = fabsf(Polygon_SignedArea(outline, count))};
    for (int y = 0; y < cells; y++)
    {
        for (int x = 0; x < cells; x++)
        {
            const Vector2d p = {low.x + ((float)x + 0.5f) * cell_w, low.y + ((float)y + 0.5f) * cell_h};
            const bool in_outline = InOutline(outline, count, p);
            const bool in_pieces = InAnyPiece(collider, p, 0.0f);
            const float area = cell_w * cell_h;
            coverage.union_area += in_pieces ? area : 0.0f;
            coverage.missed_area += (in_outline && !in_pieces) ? area : 0.0f;
            coverage.overfill_area += (in_pieces && !in_outline) ? area : 0.0f;
        }
    }
    return coverage;
}
// The shared structural checks of any fit: every piece convex, every outline corner (and the centre) inside a piece.
static void CheckPieces(const Collider2d *collider, const Vector2d *outline, int count, const char *label, int number)
{
    CHECK_CASE(collider->piece_count >= 1 && collider->piece_count <= COLLIDER2D_MAX_PIECES, label, number);
    for (int k = 0; k < collider->piece_count; k++)
    {
        Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
        const int corner_count = Collider2d_PiecePolygon(collider, k, corners, COLLIDER2D_MAX_PIECE_POINTS);
        CHECK_CASE(corner_count >= 3 && Polygon_IsConvex(corners, corner_count) &&
                       Polygon_SignedArea(corners, corner_count) > 0.0f,
                   label, number);
    }
    for (int i = 0; i < count; i++)
    {
        CHECK_CASE(InAnyPiece(collider, outline[i], 1e-5f), label, number);
    }
}
// Fit an outline into a fresh collider.
static Collider2d Fit(const Vector2d *outline, int count)
{
    Collider2d collider;
    Collider2d_FitToOutline(&collider, outline, count);
    return collider;
}
// Rotors of 2..10 blades: the exact chain-cut fit, one hub piece plus one piece per blade, tight to the outline.
static void TestRotors(void)
{
    printf("rotor blades -> pieces (overfill %%, missed %%)\n");
    for (int blades = 2; blades <= 10; blades++)
    {
        LArray outline = CreateVertices_Rotor(blades, 0.5f, 0.5f);
        const Vector2d *points = (const Vector2d *)outline.items;
        const int count = (int)outline.count;
        Collider2d collider = Fit(points, count);
        const Coverage c = MeasureCoverage(&collider, points, count);
        printf("  %2d -> %2d  (%.2f, %.2f)\n", blades, collider.piece_count, 100.0f * c.overfill_area / c.outline_area,
               100.0f * c.missed_area / c.outline_area);
        CHECK_CASE(collider.piece_count == blades + 1, "rotor blades", blades);
        CheckPieces(&collider, points, count, "rotor blades", blades);
        // Exact pieces: the hub notches between blades stay open (the wedge fit took them in at 3 - 7.3% overfill).
        CHECK_CASE(c.overfill_area <= 0.002f * c.outline_area, "rotor overfill", blades);
        CHECK_CASE(c.missed_area <= 0.005f * c.outline_area, "rotor missed", blades);
        ClearLArray(&outline);
    }
}
// Whether segments ab and cd cross (proper crossing; shared endpoints are not tested by the caller).
static bool SegmentsCross(Vector2d a, Vector2d b, Vector2d c, Vector2d d)
{
    const float d1 = ((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x));
    const float d2 = ((b.x - a.x) * (d.y - a.y)) - ((b.y - a.y) * (d.x - a.x));
    const float d3 = ((d.x - c.x) * (a.y - c.y)) - ((d.y - c.y) * (a.x - c.x));
    const float d4 = ((d.x - c.x) * (b.y - c.y)) - ((d.y - c.y) * (b.x - c.x));
    return ((d1 > 0.0f) != (d2 > 0.0f)) && ((d3 > 0.0f) != (d4 > 0.0f));
}
// Angle (radians, 0 .. 2 pi) of p about the centre.
static float AngleAbout(Vector2d centre, Vector2d p)
{
    float angle = atan2f(p.y - centre.y, p.x - centre.x);
    return angle < 0.0f ? angle + (2.0f * PI) : angle;
}
// Angle of the point where the edge a -> b crosses the circle of the given radius about the centre (bisection on the
// edge, whose distance from the centre changes monotonically across a tooth flank).
static float AngleAtRadius(Vector2d centre, Vector2d a, Vector2d b, float radius)
{
    const bool a_inside = hypotf(a.x - centre.x, a.y - centre.y) < radius;
    float low = 0.0f, high = 1.0f;
    for (int i = 0; i < 40; i++)
    {
        const float mid = 0.5f * (low + high);
        const Vector2d p = {a.x + (mid * (b.x - a.x)), a.y + (mid * (b.y - a.y))};
        const bool inside = hypotf(p.x - centre.x, p.y - centre.y) < radius;
        if (inside == a_inside)
        {
            low = mid;
        }
        else
        {
            high = mid;
        }
    }
    const float t = 0.5f * (low + high);
    return AngleAbout(centre, (Vector2d){a.x + (t * (b.x - a.x)), a.y + (t * (b.y - a.y))});
}
// Gear outlines of 3..16 teeth (tip radius 1): counter-clockwise, simple, root / pitch / tip radii from the module
// proportions, a root land between teeth,
// tooth and gap equal on the pitch circle, and flanks at the pressure angle from the radial line where they cross it.
static void TestGearOutline(void)
{
    printf("gear outline: teeth -> area, tooth / gap at the pitch circle (deg), flank angle (deg)\n");
    for (int teeth = GEAR_MIN_TEETH; teeth <= MAX_SHAPE_VERTICES / GEAR_POINTS_PER_TOOTH; teeth++)
    {
        // The circles the outline is built on (geometry.h): module from the tip radius 1, then pitch and root.
        const float module = 1.0f / ((0.5f * (float)teeth) + GEAR_ADDENDUM_MODULES);
        const float pitch_radius = 0.5f * module * (float)teeth;
        const float root_radius = pitch_radius - (module * GEAR_DEDENDUM_MODULES);
        LArray outline = CreateVertices_Gear(teeth, 1.0f, 1.0f);
        const Vector2d *p = (const Vector2d *)outline.items;
        const int count = (int)outline.count;
        CHECK_CASE(count == teeth * GEAR_POINTS_PER_TOOTH, "gear point count", teeth);
        CHECK_CASE(Polygon_SignedArea(p, count) > 0.0f, "gear counter-clockwise", teeth);
        // Simple: no two non-adjacent edges cross.
        bool simple = true;
        for (int i = 0; i < count; i++)
        {
            for (int j = i + 2; j < count; j++)
            {
                if (i == 0 && j == count - 1)
                {
                    continue; // Adjacent round the ring
                }
                simple = simple && !SegmentsCross(p[i], p[(i + 1) % count], p[j], p[(j + 1) % count]);
            }
        }
        CHECK_CASE(simple, "gear simple", teeth);
        // The outline is centred on its extents; the mean of the points is the rotation centre (n-fold symmetry).
        Vector2d centre = {0.0f, 0.0f};
        for (int i = 0; i < count; i++)
        {
            centre.x += p[i].x / (float)count;
            centre.y += p[i].y / (float)count;
        }
        float worst_flank = 0.0f, worst_width = 0.0f;
        float tooth_deg = 0.0f, gap_deg = 0.0f, flank_deg = 0.0f, land_radius = 0.0f;
        float land_deg = 0.0f, clearance = 0.0f; // Land width and tip clearance, in modules
        for (int k = 0; k < teeth; k++)
        {
            const Vector2d root_a = p[(k * 4)], tip_a = p[(k * 4) + 1], tip_b = p[(k * 4) + 2], root_b = p[(k * 4) + 3];
            const Vector2d next_root = p[((k + 1) % teeth) * 4];
            // Radii: tips on the tip circle; both root corners on one circle, the dedendum circle unless the land was
            // raised to keep its minimum width (few teeth).
            land_radius = hypotf(root_a.x - centre.x, root_a.y - centre.y);
            CHECK_CASE(land_radius > root_radius - 1e-4f &&
                           fabsf(hypotf(root_b.x - centre.x, root_b.y - centre.y) - land_radius) < 1e-4f &&
                           fabsf(hypotf(tip_a.x - centre.x, tip_a.y - centre.y) - 1.0f) < 1e-4f &&
                           fabsf(hypotf(tip_b.x - centre.x, tip_b.y - centre.y) - 1.0f) < 1e-4f,
                       "gear radii", teeth);
            // Flank order: each flank runs from its root corner through the pitch circle to its tip corner, so the
            // root corners are angularly wider than the tips (a trapezoid narrowing outwards).
            const float axis_angle = AngleAbout(centre, (Vector2d){0.5f * (tip_a.x + tip_b.x), 0.5f * (tip_a.y + tip_b.y)});
            float root_offset = AngleAbout(centre, root_b) - axis_angle;
            float tip_offset = AngleAbout(centre, tip_b) - axis_angle;
            root_offset += root_offset < -PI ? 2.0f * PI : (root_offset > PI ? -2.0f * PI : 0.0f);
            tip_offset += tip_offset < -PI ? 2.0f * PI : (tip_offset > PI ? -2.0f * PI : 0.0f);
            const float step = 2.0f * PI / (float)teeth;
            CHECK_CASE(tip_offset > 0.0f && tip_offset < 0.25f * step && root_offset > 0.25f * step &&
                           root_offset < 0.5f * step,
                       "gear trapezoid tooth", teeth);
            // Root land: a flat edge between this tooth's last root point and the next tooth's first, at least the
            // minimum land width.
            const float land_width = hypotf(next_root.x - root_b.x, next_root.y - root_b.y);
            const float clearance_radius =
                pitch_radius - (module * (GEAR_ADDENDUM_MODULES + GEAR_MIN_CLEARANCE_MODULES));
            const bool at_clearance = fabsf(land_radius - clearance_radius) < 1e-4f;
            CHECK_CASE(land_width > (module * GEAR_MIN_ROOT_LAND_MODULES) - 1e-4f, "gear root land", teeth);
            land_deg = land_width / module;
            // Root clearance: a mating gear of the same module, its pitch circle on this one's, reaches one addendum
            // inside this pitch circle; the land (its midpoint is its nearest point to the centre) lies deeper.
            const Vector2d land_middle = {0.5f * (root_b.x + next_root.x) - centre.x, 0.5f * (root_b.y + next_root.y) - centre.y};
            clearance = (pitch_radius - (module * GEAR_ADDENDUM_MODULES) - hypotf(land_middle.x, land_middle.y)) / module;
            CHECK_CASE(clearance >= GEAR_MIN_CLEARANCE_MODULES - 1e-3f, "gear root clearance", teeth);
            // Tooth and gap arcs where the flanks cross the pitch circle.
            const float rise = AngleAtRadius(centre, root_a, tip_a, pitch_radius);
            const float fall = AngleAtRadius(centre, tip_b, root_b, pitch_radius);
            const float next_rise = AngleAtRadius(centre, next_root, p[(((k + 1) % teeth) * 4) + 1], pitch_radius);
            float tooth = fall - rise, gap = next_rise - fall;
            tooth += tooth < 0.0f ? 2.0f * PI : 0.0f;
            gap += gap < 0.0f ? 2.0f * PI : 0.0f;
            worst_width = fmaxf(worst_width, fabsf(tooth - gap));
            tooth_deg = tooth * (180.0f / PI);
            gap_deg = gap * (180.0f / PI);
            // Flank lean from the radial line through the point where the rising flank crosses the pitch circle.
            const Vector2d radial = {cosf(rise), sinf(rise)};
            const Vector2d flank = {tip_a.x - root_a.x, tip_a.y - root_a.y};
            const float cosine = ((radial.x * flank.x) + (radial.y * flank.y)) / hypotf(flank.x, flank.y);
            flank_deg = acosf(cosine) * (180.0f / PI);
            // 20 degrees, except where the land sits on the minimum-clearance circle with 20 degree flanks too close
            // together there (3, 4 teeth): steeper, never shallower.
            worst_flank = fmaxf(worst_flank, at_clearance ? fmaxf(flank_deg - GEAR_PRESSURE_ANGLE_DEGREES, 0.0f)
                                                          : fabsf(flank_deg - GEAR_PRESSURE_ANGLE_DEGREES));
        }
        printf("  %2d -> %.3f, %.3f / %.3f, %.2f  (module %.3f, pitch %.3f, root land %.3f: %.2f m wide, %.2f m "
               "clearance)\n",
               teeth, Polygon_SignedArea(p, count), tooth_deg, gap_deg, flank_deg, module, pitch_radius, land_radius,
               land_deg, clearance);
        CHECK_CASE(worst_width < 1e-3f, "gear tooth equals gap at pitch circle", teeth);
        CHECK_CASE(worst_flank < 0.1f, "gear pressure angle", teeth);
        ClearLArray(&outline);
    }
}
// Gears of 3..16 teeth: hub + one piece per tooth (teeth + 1 pieces) while the piece cap allows (3..15), else the
// convex hull (16).
static void TestGears(void)
{
    printf("gear teeth -> pieces (overfill %%, missed %%)\n");
    for (int teeth = GEAR_MIN_TEETH; teeth <= MAX_SHAPE_VERTICES / GEAR_POINTS_PER_TOOTH; teeth++)
    {
        LArray outline = CreateVertices_Gear(teeth, 0.5f, 0.5f);
        const Vector2d *points = (const Vector2d *)outline.items;
        const int count = (int)outline.count;
        Collider2d collider = Fit(points, count);
        const Coverage c = MeasureCoverage(&collider, points, count);
        // The two decompositions' own piece counts with no cap, to show which one the fit took.
        int sizes[MAX_SHAPE_VERTICES];
        int indices[3 * MAX_SHAPE_VERTICES];
        const int exact = Polygon_ConvexDecompose(points, count, MAX_SHAPE_VERTICES, sizes, indices);
        const int wedges = Polygon_ConvexDecomposeFromCentre(points, count, ZERO_VECTOR_2D, MAX_SHAPE_VERTICES, sizes,
                                                             indices);
        printf("  %2d -> %2d  (%.2f, %.2f)  [exact %d, centre wedges %d]\n", teeth, collider.piece_count,
               100.0f * c.overfill_area / c.outline_area, 100.0f * c.missed_area / c.outline_area, exact, wedges);
        CheckPieces(&collider, points, count, "gear teeth", teeth);
        if (teeth + 1 <= COLLIDER2D_MAX_PIECES)
        {
            // Hub (the root lands, one convex polygon) plus one piece per tooth, exactly the outline.
            CHECK_CASE(collider.piece_count == teeth + 1, "gear pieces", teeth);
            CHECK_CASE(c.overfill_area <= 0.002f * c.outline_area, "gear overfill", teeth);
            CHECK_CASE(c.missed_area <= 0.002f * c.outline_area, "gear missed", teeth);
        }
        else
        {
            // Hub + teeth is over the cap (16 teeth: 17 pieces) and the centre wedges of a tooth and its root land
            // overfill more than 2% (32 wedges), so the fit is the outline's convex hull.
            CHECK_CASE(collider.piece_count == 1, "gear hull", teeth);
            CHECK_CASE(c.missed_area <= 0.005f * c.outline_area, "gear hull missed", teeth);
        }
        ClearLArray(&outline);
    }
}// Fit and check an ordinary convex outline: one piece covering it exactly.
static void CheckConvexShape(const char *label, const Vector2d *points, int count)
{
    Collider2d collider = Fit(points, count);
    CheckPieces(&collider, points, count, label, count);
    CHECK_CASE(collider.piece_count == 1, label, count);
    const Coverage c = MeasureCoverage(&collider, points, count);
    CHECK_CASE(fabsf(c.union_area - c.outline_area) <= 0.01f * c.outline_area, label, count);
}
// The 2D prefab shapes (convex ones): capsule, circle, hexagon, hex wedge, octagon, pentagon, rectangle, rhombus, right
// triangle, square, triangle.
static void TestPrefabShapes(void)
{
    const Vector2d capsule[] = {{0.35f, -0.25f}, {0.475f, -0.2165f}, {0.5665f, -0.125f}, {0.6f, 0.0f},
                                {0.5665f, 0.125f}, {0.475f, 0.2165f}, {0.35f, 0.25f}, {-0.35f, 0.25f},
                                {-0.475f, 0.2165f}, {-0.5665f, 0.125f}, {-0.6f, 0.0f}, {-0.5665f, -0.125f},
                                {-0.475f, -0.2165f}, {-0.35f, -0.25f}};
    const Vector2d hex_wedge[] = {{0.7f, 0.0f}, {0.2f, 0.5f}, {-0.4f, 0.5f}, {-0.6f, 0.0f}, {-0.4f, -0.5f}, {0.2f, -0.5f}};
    const Vector2d rhombus[] = {{0.5f, 0.0f}, {0.0f, 0.35f}, {-0.5f, 0.0f}, {0.0f, -0.35f}};
    const Vector2d right_triangle[] = {{-0.267f, -0.267f}, {0.533f, -0.267f}, {-0.267f, 0.533f}};
    const Vector2d rectangle[] = {{-0.6f, -0.4f}, {0.6f, -0.4f}, {0.6f, 0.4f}, {-0.6f, 0.4f}};
    const Vector2d square[] = {{-0.4f, -0.4f}, {0.4f, -0.4f}, {0.4f, 0.4f}, {-0.4f, 0.4f}};
    CheckConvexShape("capsule", capsule, (int)(sizeof capsule / sizeof capsule[0]));
    CheckConvexShape("hex wedge", hex_wedge, (int)(sizeof hex_wedge / sizeof hex_wedge[0]));
    CheckConvexShape("rhombus", rhombus, 4);
    CheckConvexShape("right triangle", right_triangle, 3);
    CheckConvexShape("rectangle", rectangle, 4);
    CheckConvexShape("square", square, 4);
    // Regular polygons (CreateVertices_Symmetric): triangle, pentagon, hexagon, octagon and a 32-sided circle.
    const int sides[] = {3, 5, 6, 8, 32};
    for (size_t i = 0; i < sizeof sides / sizeof sides[0]; i++)
    {
        LArray outline = CreateVertices_Symmetric(sides[i], 0.4f, 0.4f);
        CheckConvexShape("regular polygon", (const Vector2d *)outline.items, (int)outline.count);
        ClearLArray(&outline);
    }
}
// A concave outline the origin cannot see all of: the fit must be exactly Hertel-Mehlhorn's (same piece count, pieces
// covering the outline and nothing else).
static void CheckExactDecomposition(const char *label, const Vector2d *points, int count)
{
    int sizes[COLLIDER2D_MAX_PIECES];
    int indices[COLLIDER2D_MAX_POINTS];
    const int expected = Polygon_ConvexDecompose(points, count, COLLIDER2D_MAX_PIECES, sizes, indices);
    // The centre-wedge fit must refuse these (the origin sits outside, or sees an edge from behind).
    int wedge_sizes[COLLIDER2D_MAX_PIECES];
    int wedge_indices[COLLIDER2D_MAX_POINTS];
    CHECK_CASE(Polygon_ConvexDecomposeFromCentre(points, count, ZERO_VECTOR_2D, COLLIDER2D_MAX_PIECES, wedge_sizes,
                                                 wedge_indices) == 0,
               label, count);
    Collider2d collider = Fit(points, count);
    CheckPieces(&collider, points, count, label, count);
    CHECK_CASE(expected > 1 && collider.piece_count == expected, label, expected);
    const Coverage c = MeasureCoverage(&collider, points, count);
    CHECK_CASE(c.overfill_area <= 0.001f * c.outline_area && c.missed_area <= 0.005f * c.outline_area, label, count);
    printf("  %-3s -> %d pieces (Hertel-Mehlhorn %d)\n", label, collider.piece_count, expected);
}
// Non-star concave outlines: an L, a U and a C, with the origin well outside.
static void TestConcaveShapes(void)
{
    printf("concave shapes\n");
    const Vector2d l_shape[] = {{3, 3}, {6, 3}, {6, 4}, {4, 4}, {4, 7}, {3, 7}};
    const Vector2d u_shape[] = {{3, 3}, {4, 3}, {4, 6}, {5, 6}, {5, 3}, {6, 3}, {6, 7}, {3, 7}};
    const Vector2d c_shape[] = {{3, 3}, {7, 3}, {7, 4}, {4, 4}, {4, 6}, {7, 6}, {7, 7}, {3, 7}};
    CheckExactDecomposition("L", l_shape, 6);
    CheckExactDecomposition("U", u_shape, 8);
    CheckExactDecomposition("C", c_shape, 8);
    // A clockwise outline gives the same pieces as its reverse.
    Vector2d reversed[8];
    for (int i = 0; i < 8; i++)
    {
        reversed[i] = u_shape[7 - i];
    }
    Collider2d forward = Fit(u_shape, 8);
    Collider2d backward = Fit(reversed, 8);
    CHECK(forward.piece_count == backward.piece_count);
}
// The centre-wedge function's own contract: refuses what it cannot see all of, honours the cap and either winding.
static void TestWedgeContract(void)
{
    int sizes[COLLIDER2D_MAX_PIECES];
    int indices[COLLIDER2D_MAX_POINTS];
    LArray rotor = CreateVertices_Rotor(4, 0.5f, 0.5f);
    const Vector2d *points = (const Vector2d *)rotor.items;
    const int count = (int)rotor.count;
    CHECK(Polygon_ConvexDecomposeFromCentre(points, count, ZERO_VECTOR_2D, COLLIDER2D_MAX_PIECES, sizes, indices) == 4);
    CHECK(Polygon_ConvexDecomposeFromCentre(points, count, ZERO_VECTOR_2D, 3, sizes, indices) == 0); // Over the cap
    CHECK(Polygon_ConvexDecomposeFromCentre(points, count, (Vector2d){5.0f, 5.0f}, COLLIDER2D_MAX_PIECES, sizes,
                                            indices) == 0); // A centre outside the outline
    CHECK(Polygon_ConvexDecomposeFromCentre(points, 2, ZERO_VECTOR_2D, COLLIDER2D_MAX_PIECES, sizes, indices) == 0);
    // The reversed (clockwise) rotor decomposes the same way.
    Vector2d reversed[MAX_SHAPE_VERTICES];
    for (int i = 0; i < count; i++)
    {
        reversed[i] = points[count - 1 - i];
    }
    CHECK(Polygon_ConvexDecomposeFromCentre(reversed, count, ZERO_VECTOR_2D, COLLIDER2D_MAX_PIECES, sizes, indices) == 4);
    // The centre appears in every blade piece, and no index runs past the outline.
    int read = 0;
    for (int piece = 0; piece < 4; piece++)
    {
        bool has_centre = false;
        for (int corner = 0; corner < sizes[piece]; corner++, read++)
        {
            has_centre = has_centre || indices[read] == POLYGON_CENTRE_INDEX;
            CHECK(indices[read] >= POLYGON_CENTRE_INDEX && indices[read] < count);
        }
        CHECK(has_centre);
    }
    ClearLArray(&rotor);
}
// Whether two colliders hold the same pieces and corners, bit for bit.
static bool SameCollider(const Collider2d *a, const Collider2d *b)
{
    if (a->piece_count != b->piece_count || a->point_count != b->point_count)
    {
        return false;
    }
    for (int k = 0; k < a->piece_count; k++)
    {
        const Piece2d *pa = &a->pieces[k];
        const Piece2d *pb = &b->pieces[k];
        if (pa->shape != pb->shape || pa->offset.x != pb->offset.x || pa->offset.y != pb->offset.y ||
            pa->angle != pb->angle || pa->first != pb->first || pa->count != pb->count)
        {
            return false;
        }
    }
    return memcmp(a->points, b->points, (size_t)a->point_count * sizeof(Vector2d)) == 0;
}
// A custom collider (as the user's edit leaves it) of a gear's or rotor's fitted pieces, saved and read back both ways
// (scene text and prefab cJSON): more than the old 8 pieces must round-trip exactly, and so must 8 or fewer.
static void TestSaveLoad(int teeth, bool rotor)
{
    LArray outline = rotor ? CreateVertices_Rotor(teeth, 0.5f, 0.5f) : CreateVertices_Gear(teeth, 0.5f, 0.5f);
    Collider2d fitted = Fit((const Vector2d *)outline.items, (int)outline.count);
    ClearLArray(&outline);
    // SetPieces takes copies (its points must not alias the collider's) and marks the collider custom.
    Piece2d pieces[COLLIDER2D_MAX_PIECES];
    Vector2d points[COLLIDER2D_MAX_POINTS];
    memcpy(pieces, fitted.pieces, sizeof pieces);
    memcpy(points, fitted.points, sizeof points);
    Collider2d custom = {0};
    CHECK_CASE(Collider2d_SetPieces(&custom, pieces, fitted.piece_count, points, fitted.point_count) && custom.custom,
               "save pieces", fitted.piece_count);
    // Scene text: `,"pieces":[...]` wrapped into an object.
    s_scene_length = 0;
    SceneWrite_Printf(NULL, "{\"x\":0");
    Collider2dJson_WriteScene(NULL, &custom);
    SceneWrite_Printf(NULL, "}");
    cJSON *scene = cJSON_Parse(s_scene_text);
    Collider2d from_scene = {0};
    CHECK_CASE(scene && Collider2dJson_Parse(cJSON_GetObjectItemCaseSensitive(scene, "pieces"), &from_scene) &&
                   SameCollider(&custom, &from_scene),
               "scene round trip", custom.piece_count);
    cJSON_Delete(scene);
    // Prefab cJSON.
    cJSON *prefab = cJSON_CreateObject();
    Collider2dJson_AddToObject(prefab, &custom);
    char *text = cJSON_PrintUnformatted(prefab);
    cJSON *reread = cJSON_Parse(text);
    Collider2d from_prefab = {0};
    CHECK_CASE(reread && Collider2dJson_Parse(cJSON_GetObjectItemCaseSensitive(reread, "pieces"), &from_prefab) &&
                   SameCollider(&custom, &from_prefab),
               "prefab round trip", custom.piece_count);
    printf("  %s %2d: %2d pieces, %2d points saved and read back\n", rotor ? "rotor" : "gear ", teeth, custom.piece_count,
           custom.point_count);
    cJSON_free(text);
    cJSON_Delete(reread);
    cJSON_Delete(prefab);
}int main(void)
{
    printf("sizeof Piece2d %zu, Collider2d %zu (max %d pieces, %d points)\n", sizeof(Piece2d), sizeof(Collider2d),
           COLLIDER2D_MAX_PIECES, COLLIDER2D_MAX_POINTS);
    TestRotors();
    TestGearOutline();
    TestGears();
    TestPrefabShapes();
    TestConcaveShapes();
    TestWedgeContract();
    printf("save and load\n");
    TestSaveLoad(15, false); // 16 pieces (over the old cap of 8)
    TestSaveLoad(11, false); // 12 pieces
    TestSaveLoad(7, true);   // 8 pieces (the old cap)
    TestSaveLoad(2, true);   // 3 pieces
    if (s_failures == 0)
    {
        printf("collider2d fit: all checks passed\n");
        return 0;
    }
    printf("collider2d fit: %d check(s) failed\n", s_failures);
    return 1;
}
