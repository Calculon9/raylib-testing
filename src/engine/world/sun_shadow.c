#include <math.h>
#include <stddef.h> // size_t
#include "world/sun_shadow.h"
#include "common/log.h"

#define SUN_SHADOW_LADDER_LIMIT 64   // Ladder levels tried before giving up (the needed width is finite, so it ends sooner)
#define SUN_SHADOW_PLACEMENT_TOLERANCE 1e-4f

// A row of the clip transform: x, y, z coefficients and the constant.
typedef struct SunShadowRow
{
    float x, y, z, constant;
} SunShadowRow;

// The finest texel on the fixed ladder (SUN_SHADOW_TEXEL_MIN times SUN_SHADOW_TEXEL_STEP to a whole power) whose map of
// SUN_SHADOW_MAP_SIZE texels covers `extent` root units. The size depends only on the ladder level, never on the exact
// view, so a snapped grid does not shift while the view changes inside one level. Returns 0 when it cannot be covered.
static float LadderTexel(float extent)
{
    float texel = SUN_SHADOW_TEXEL_MIN;
    for (int level = 0; level < SUN_SHADOW_LADDER_LIMIT; level++)
    {
        if (texel * (float)SUN_SHADOW_MAP_SIZE >= extent)
        {
            return texel;
        }
        texel *= SUN_SHADOW_TEXEL_STEP;
    }
    return 0.0f;
}

// Rows written as rows become the columns of our column-major matrix (a transpose).
static Matrix4x4 MatrixFromRows(SunShadowRow r0, SunShadowRow r1, SunShadowRow r2, SunShadowRow r3)
{
    return (Matrix4x4){(Vector4d){r0.x, r1.x, r2.x, r3.x}, (Vector4d){r0.y, r1.y, r2.y, r3.y},
                       (Vector4d){r0.z, r1.z, r2.z, r3.z}, (Vector4d){r0.constant, r1.constant, r2.constant, r3.constant}};
}

bool SunShadow_Fit(Vector2d toward_sun, float elevation, Vector2d min, Vector2d max, float min_height, float max_height,
                   SunShadowFit *out)
{
    if (!out || !isfinite(toward_sun.x) || !isfinite(toward_sun.y) || !isfinite(elevation) || !isfinite(min.x) ||
        !isfinite(min.y) || !isfinite(max.x) || !isfinite(max.y) || !isfinite(min_height) || !isfinite(max_height) ||
        elevation <= SUN_SHADOW_MIN_ELEVATION || max.x < min.x || max.y < min.y || max_height < SUN_SHADOW_MIN_HEIGHT)
    {
        return false;
    }
    float heading_length = sqrtf((toward_sun.x * toward_sun.x) + (toward_sun.y * toward_sun.y));
    if (heading_length < 1e-6f)
    {
        return false; // No direction to the sun
    }
    if (max_height > SUN_SHADOW_MAX_HEIGHT)
    {
        max_height = SUN_SHADOW_MAX_HEIGHT;
    }
    // The lowest receiver: never above the ground (the ground itself always receives), and no lower than the cap.
    min_height = fminf(fmaxf(min_height, -SUN_SHADOW_MAX_HEIGHT), 0.0f);
    const float tx = toward_sun.x / heading_length;
    const float ty = toward_sun.y / heading_length;
    const float cos_e = cosf(elevation);
    const float sin_e = sinf(elevation);
    // The sun's axes: D toward the sun, R sideways (from the heading, so it exists even straight overhead), U = D x R.
    const Vector3d axis_d = {cos_e * tx, cos_e * ty, sin_e};
    const Vector3d axis_r = {-ty, tx, 0.0f};
    const Vector3d axis_u = {-sin_e * tx, -sin_e * ty, cos_e};

    // The region's corners at the lowest floor and at the scene's height: sideways and up extents from all eight. Depth
    // comes from the four corners on the ground plane (z = 0), then is widened below for the lowest floor and the height.
    // (A ray from a receiver to a caster travels at most (max_height - min_height) / sin(e) toward the sun.)
    float r_min = INFINITY, r_max = -INFINITY, u_min = INFINITY, u_max = -INFINITY, d_min = INFINITY, d_max = -INFINITY;
    for (int corner = 0; corner < 8; corner++)
    {
        const Vector3d p = {(corner & 1) ? max.x : min.x, (corner & 2) ? max.y : min.y, (corner & 4) ? max_height : min_height};
        const float r = VectorDot_3d(p, axis_r);
        const float u = VectorDot_3d(p, axis_u);
        r_min = fminf(r_min, r);
        r_max = fmaxf(r_max, r);
        u_min = fminf(u_min, u);
        u_max = fmaxf(u_max, u);
        if (!(corner & 4))
        {
            // The ground plane's depth (the corner's own z is removed, so a sunken floor is accounted for below).
            const float d = VectorDot_3d((Vector3d){p.x, p.y, 0.0f}, axis_d);
            d_min = fminf(d_min, d);
            d_max = fmaxf(d_max, d);
        }
    }
    // A receiver at min_height lies nearer the viewer by min_height * sin(e) (a smaller depth than the ground), and a
    // caster reaches (max_height - min_height) / sin(e) farther along the light than a receiver at the lowest floor.
    d_max += ((max_height - min_height) / sin_e) + 1.0f;
    d_min += (min_height * sin_e) - 1.0f;

    // A texel from the fixed ladder per axis; the map is centred on the region with its origin snapped to whole texels
    // from light-space zero, so panning moves the map by whole texels and an edge never swims.
    const float texel_r = LadderTexel(r_max - r_min + 2.0f);
    const float texel_u = LadderTexel(u_max - u_min + 2.0f);
    if (texel_r <= 0.0f || texel_u <= 0.0f)
    {
        return false;
    }
    const float width_r = texel_r * (float)SUN_SHADOW_MAP_SIZE;
    const float width_u = texel_u * (float)SUN_SHADOW_MAP_SIZE;
    const float origin_r = floorf((((r_min + r_max) * 0.5f) - (0.5f * width_r)) / texel_r) * texel_r;
    const float origin_u = floorf((((u_min + u_max) * 0.5f) - (0.5f * width_u)) / texel_u) * texel_u;
    const float depth_range = d_max - d_min;

    // Clip x and y span -1 .. 1 across the map; z is -1 at the near (sun) end and 1 at the far end.
    const float scale_r = 2.0f / width_r;
    const float scale_u = 2.0f / width_u;
    const float scale_d = -2.0f / depth_range;
    out->root_to_clip = MatrixFromRows(
        (SunShadowRow){scale_r * axis_r.x, scale_r * axis_r.y, scale_r * axis_r.z, (-origin_r * scale_r) - 1.0f},
        (SunShadowRow){scale_u * axis_u.x, scale_u * axis_u.y, scale_u * axis_u.z, (-origin_u * scale_u) - 1.0f},
        (SunShadowRow){scale_d * axis_d.x, scale_d * axis_d.y, scale_d * axis_d.z, (d_max * 2.0f / depth_range) - 1.0f},
        (SunShadowRow){0.0f, 0.0f, 0.0f, 1.0f});
    out->texel_world = fmaxf(texel_r, texel_u);
    out->depth_range = depth_range;
    return true;
}

float SunShadow_QuantiseHeight(float height)
{
    if (!isfinite(height) || height < SUN_SHADOW_MIN_HEIGHT)
    {
        return 0.0f; // Nothing stands up: tested on the raw value, before the rounding would turn it into a whole step
    }
    if (height > SUN_SHADOW_MAX_HEIGHT)
    {
        return SUN_SHADOW_MAX_HEIGHT;
    }
    return ceilf(height / SUN_SHADOW_QUANTUM) * SUN_SHADOW_QUANTUM;
}

bool SunShadow_PlacementShares(const Matrix4x4 *local_to_root, float *out_scale)
{
    if (!local_to_root)
    {
        return false;
    }
    const Matrix4x4 *m = local_to_root;
    const float entries[] = {m->col1.x, m->col1.y, m->col1.z, m->col1.w, m->col2.x, m->col2.y, m->col2.z, m->col2.w,
                             m->col3.x, m->col3.y, m->col3.z, m->col3.w, m->col4.x, m->col4.y, m->col4.z, m->col4.w};
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
    {
        if (!isfinite(entries[i]))
        {
            return false;
        }
    }
    const float scale = m->col1.x;
    const float tolerance = SUN_SHADOW_PLACEMENT_TOLERANCE * fabsf(scale);
    if (!(scale > 0.0f) || fabsf(m->col2.y - scale) > tolerance || fabsf(m->col3.z - scale) > tolerance ||
        fabsf(m->col1.y) > tolerance || fabsf(m->col1.z) > tolerance || fabsf(m->col2.x) > tolerance ||
        fabsf(m->col2.z) > tolerance || fabsf(m->col3.x) > tolerance || fabsf(m->col3.y) > tolerance ||
        fabsf(m->col1.w) > tolerance || fabsf(m->col2.w) > tolerance || fabsf(m->col3.w) > tolerance ||
        fabsf(m->col4.w - 1.0f) > SUN_SHADOW_PLACEMENT_TOLERANCE)
    {
        // Rotated, mirrored, stretched (a z scale unlike the xy scale included) or projective: its local sun direction
        // is not the root's. A z translation (col4.z) is allowed: it moves the world without changing that direction.
        return false;
    }
    if (out_scale)
    {
        *out_scale = scale;
    }
    return true;
}

// Clip-space position of root point p under a fit.
static Vector3d FitClip(const SunShadowFit *fit, Vector3d p)
{
    return Matrix4x4_TransformPoint(fit->root_to_clip, p, NULL);
}

float SunShadow_Verify(void)
{
    const float elevations[] = {0.1745f, 0.5236f, 0.8727f, 1.5708f}; // 10, 30, 50, 90 degrees
    const float headings[] = {0.0f, 1.5708f, 3.7874f};               // 0, 90, 217 degrees
    const Vector2d region_min = {-40.0f, -30.0f};
    const Vector2d region_max = {60.0f, 70.0f};
    const float height = 24.0f;
    // Receiver floors: on the ground, a raised world (+10) and a sunken one (-12). The lowest floor widens the fit.
    const float floors[] = {0.0f, 10.0f, -12.0f};
    float worst = 0.0f;   // Largest ray-test or containment error, root units
    int failures = 0;     // Checks of the other kinds that failed
    int samples = 0;
    for (size_t e = 0; e < sizeof(elevations) / sizeof(elevations[0]); e++)
    {
        for (size_t h = 0; h < sizeof(headings) / sizeof(headings[0]); h++)
        {
            const Vector2d toward = {cosf(headings[h]), sinf(headings[h])};
            SunShadowFit fit;
            if (!SunShadow_Fit(toward, elevations[e], region_min, region_max, -12.0f, height, &fit))
            {
                failures++;
                continue;
            }
            const float root_per_clip = 0.5f * fit.texel_world * (float)SUN_SHADOW_MAP_SIZE;
            const Vector3d to_sun = {cosf(elevations[e]) * toward.x, cosf(elevations[e]) * toward.y, sinf(elevations[e])};
            // Ground points and points raised along the light must share clip x and y, and stay inside the clip cube.
            for (size_t f = 0; f < sizeof(floors) / sizeof(floors[0]); f++)
            {
                for (int i = 0; i <= 4; i++)
                {
                    for (int j = 0; j <= 4; j++)
                    {
                        const Vector3d ground = {region_min.x + ((region_max.x - region_min.x) * (float)i * 0.25f),
                                                 region_min.y + ((region_max.y - region_min.y) * (float)j * 0.25f),
                                                 floors[f]};
                        // Reaches 90 percent of the scene's height from this floor.
                        const float travel = ((height * 0.9f) - floors[f]) / to_sun.z;
                        const Vector3d raised = VectorSum_3d(ground, VectorScale_3d(to_sun, travel));
                        const Vector3d a = FitClip(&fit, ground);
                        const Vector3d b = FitClip(&fit, raised);
                        worst = fmaxf(worst, fmaxf(fabsf(a.x - b.x), fabsf(a.y - b.y)) * root_per_clip);
                        if (fabsf(a.x) > 1.0f || fabsf(a.y) > 1.0f || fabsf(a.z) > 1.0f || fabsf(b.z) > 1.0f || b.z >= a.z)
                        {
                            failures++; // Outside the map, or the caster is not nearer the sun than what it shades
                        }
                        samples++;
                    }
                }
            }
            // The texel must be a whole power of the ladder step.
            const float level = logf(fit.texel_world / SUN_SHADOW_TEXEL_MIN) / logf(SUN_SHADOW_TEXEL_STEP);
            if (fabsf(level - roundf(level)) > 0.01f)
            {
                failures++;
            }
            // Moving the region by less than a texel keeps the grid: a point's texel coordinate changes by a whole number.
            SunShadowFit moved;
            const Vector2d shift = {0.37f, -0.21f};
            if (SunShadow_Fit(toward, elevations[e], (Vector2d){region_min.x + shift.x, region_min.y + shift.y},
                              (Vector2d){region_max.x + shift.x, region_max.y + shift.y}, -12.0f, height, &moved) &&
                moved.texel_world == fit.texel_world)
            {
                const Vector3d probe = {3.0f, 4.0f, 0.0f};
                const float texels_a = (FitClip(&fit, probe).x + 1.0f) * 0.5f * (float)SUN_SHADOW_MAP_SIZE;
                const float texels_b = (FitClip(&moved, probe).x + 1.0f) * 0.5f * (float)SUN_SHADOW_MAP_SIZE;
                const float difference = texels_a - texels_b;
                if (fabsf(difference - roundf(difference)) > 0.02f)
                {
                    failures++;
                }
            }
        }
    }
    // The bias widening must cover every elevation the map is used at: 1 / tan(minimum elevation) <= the clamp.
    if (SUN_SHADOW_SLOPE_CLAMP < 1.0f / tanf(SUN_SHADOW_MIN_ELEVATION))
    {
        failures++;
    }
    // Placement: identity, translation and uniform scale share; rotation, mirroring and stretching do not.
    const Matrix4x4 scaled = {(Vector4d){2, 0, 0, 0}, (Vector4d){0, 2, 0, 0}, (Vector4d){0, 0, 2, 0}, (Vector4d){5, -3, 0, 1}};
    const Matrix4x4 rotated = {(Vector4d){0, 1, 0, 0}, (Vector4d){-1, 0, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, 0, 1}};
    const Matrix4x4 mirrored = {(Vector4d){-1, 0, 0, 0}, (Vector4d){0, 1, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, 0, 1}};
    const Matrix4x4 stretched = {(Vector4d){1, 0, 0, 0}, (Vector4d){0, 2, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, 0, 1}};
    // A raised and a sunken world (a pure z translation) share; a z scale that differs from the xy scale does not.
    const Matrix4x4 raised_world = {(Vector4d){1, 0, 0, 0}, (Vector4d){0, 1, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, 10, 1}};
    const Matrix4x4 sunken_world = {(Vector4d){1, 0, 0, 0}, (Vector4d){0, 1, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, -12, 1}};
    const Matrix4x4 tall_world = {(Vector4d){1, 0, 0, 0}, (Vector4d){0, 1, 0, 0}, (Vector4d){0, 0, 2, 0}, (Vector4d){0, 0, 10, 1}};
    float scale = 0.0f;
    const Matrix4x4 identity = IDENTITY_MATRIX_4x4;
    if (!SunShadow_PlacementShares(&identity, &scale) || scale != 1.0f ||
        !SunShadow_PlacementShares(&scaled, &scale) || scale != 2.0f || SunShadow_PlacementShares(&rotated, NULL) ||
        SunShadow_PlacementShares(&mirrored, NULL) || SunShadow_PlacementShares(&stretched, NULL) ||
        !SunShadow_PlacementShares(&raised_world, &scale) || scale != 1.0f ||
        !SunShadow_PlacementShares(&sunken_world, &scale) || scale != 1.0f || SunShadow_PlacementShares(&tall_world, NULL))
    {
        failures++;
    }
    LOG_INFO("SUN SHADOW: ray test within %.4f units over %d samples, %d other check(s) failed\n", worst, samples,
             failures);
    return (failures > 0) ? fmaxf(worst, 1.0f) : worst;
}
