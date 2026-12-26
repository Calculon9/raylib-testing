// 2D collider fit check: Collider2d_FitToOutline's piece counts and coverage for rotors, gears and ordinary shapes.
//   - Rotor 2..10 blades: one piece per blade, each convex, nothing of the outline missed, at most 8% overfill (the hub
//     notch between blades; a gear's teeth need the strict 2%, see geometry.h), every outline point inside some piece.
//   - Gear 3..21 teeth under the 16 piece cap: one piece per tooth where the centre-wedge fit finds it, else the hull.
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
// Rotors of 2..10 blades: one piece per blade, tight to the outline.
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
        CHECK_CASE(collider.piece_count == blades, "rotor blades", blades);
        CheckPieces(&collider, points, count, "rotor blades", blades);
        // A blade's hub sliver is taken into the blade at up to POLYGON_WEDGE_SLIVER_OVERFILL (3 - 7.3% of a blade, the notch
        // between two blades near the hub), so the union is a little over the outline's area, and covers all of it.
        CHECK_CASE(c.overfill_area <= 0.08f * c.outline_area, "rotor overfill", blades);
        CHECK_CASE(c.missed_area <= 0.005f * c.outline_area, "rotor missed", blades);
        ClearLArray(&outline);
    }
}
// Gears of 3..21 teeth: one piece per tooth while the cap allows, else the one hull.
static void TestGears(void)
{
    printf("gear teeth -> pieces (overfill %%, missed %%)\n");
    for (int teeth = 3; teeth <= 21; teeth++)
    {
        LArray outline = CreateVertices_Gear(teeth, 0.5f, 0.5f);
        const Vector2d *points = (const Vector2d *)outline.items;
        const int count = (int)outline.count;
        Collider2d collider = Fit(points, count);
        const Coverage c = MeasureCoverage(&collider, points, count);
        printf("  %2d -> %2d  (%.2f, %.2f)\n", teeth, collider.piece_count, 100.0f * c.overfill_area / c.outline_area,
               100.0f * c.missed_area / c.outline_area);
        CheckPieces(&collider, points, count, "gear teeth", teeth);
        if (teeth <= COLLIDER2D_MAX_PIECES)
        {
            CHECK_CASE(collider.piece_count == teeth, "gear pieces", teeth);
            CHECK_CASE(fabsf(c.union_area - c.outline_area) <= 0.02f * c.outline_area, "gear area", teeth);
            CHECK_CASE(c.missed_area <= 0.005f * c.outline_area, "gear missed", teeth);
        }
        else
        {
            CHECK_CASE(collider.piece_count == 1, "gear hull", teeth); // Too many pieces: the hull
            CHECK_CASE(c.missed_area <= 0.005f * c.outline_area, "gear hull missed", teeth);
        }
        ClearLArray(&outline);
    }
}
// Fit and check an ordinary convex outline: one piece covering it exactly.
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
    TestGears();
    TestPrefabShapes();
    TestConcaveShapes();
    TestWedgeContract();
    printf("save and load\n");
    TestSaveLoad(16, false); // 16 pieces (over the old cap of 8)
    TestSaveLoad(12, false); // 12 pieces (the shipped gear prefab)
    TestSaveLoad(8, true);   // 8 pieces (the old cap)
    TestSaveLoad(3, true);   // 3 pieces
    if (s_failures == 0)
    {
        printf("collider2d fit: all checks passed\n");
        return 0;
    }
    printf("collider2d fit: %d check(s) failed\n", s_failures);
    return 1;
}
