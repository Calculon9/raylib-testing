#include <math.h>
#include <stddef.h> // size_t
#include "world/point_shadow.h"
#include "common/log.h"

#define POINT_SHADOW_ROOT_HALF 0.70710678f // 1 / sqrt(2): the side planes of a face's pyramid are at 45 degrees

// Per face, in the order +X, -X, +Y, -Y, +Z, -Z: right, up, forward. The shader reads this same table (uPointShadowAxes),
// so the faces it picks and the faces rendered cannot differ. Each triple is orthonormal; the handedness of some faces is
// mirrored, which does not matter because both sides of every triangle are drawn.
static const float face_axes[POINT_SHADOW_FACES * 9] = {
    0.0f, 1.0f, 0.0f,   0.0f, 0.0f, 1.0f,   1.0f, 0.0f, 0.0f,  // +X
    0.0f, -1.0f, 0.0f,  0.0f, 0.0f, 1.0f,   -1.0f, 0.0f, 0.0f, // -X
    -1.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,   0.0f, 1.0f, 0.0f,  // +Y
    1.0f, 0.0f, 0.0f,   0.0f, 0.0f, 1.0f,   0.0f, -1.0f, 0.0f, // -Y
    1.0f, 0.0f, 0.0f,   0.0f, 1.0f, 0.0f,   0.0f, 0.0f, 1.0f,  // +Z
    1.0f, 0.0f, 0.0f,   0.0f, -1.0f, 0.0f,  0.0f, 0.0f, -1.0f, // -Z
};

// A row of the clip transform: x, y, z coefficients and the constant.
typedef struct PointShadowRow
{
    float x, y, z, constant;
} PointShadowRow;

// Rows written as rows become the columns of our column-major matrix (a transpose), as sun_shadow.c does.
static Matrix4x4 MatrixFromRows(PointShadowRow r0, PointShadowRow r1, PointShadowRow r2, PointShadowRow r3)
{
    return (Matrix4x4){(Vector4d){r0.x, r1.x, r2.x, r3.x}, (Vector4d){r0.y, r1.y, r2.y, r3.y},
                       (Vector4d){r0.z, r1.z, r2.z, r3.z}, (Vector4d){r0.constant, r1.constant, r2.constant, r3.constant}};
}

// One of a face's axes (0 right, 1 up, 2 forward) as a vector.
static Vector3d FaceAxis(int face, int which)
{
    const float *a = &face_axes[(face * 9) + (which * 3)];
    return (Vector3d){a[0], a[1], a[2]};
}

// The scale of a face's clip x and y: the 90 degree square of directions spans texels GUARD .. SIZE - GUARD.
static float FaceClipScale(void)
{
    return (float)(POINT_SHADOW_FACE_SIZE - (2 * POINT_SHADOW_GUARD_TEXELS)) / (float)POINT_SHADOW_FACE_SIZE;
}

const float *PointShadow_FaceAxes(void)
{
    return face_axes;
}

bool PointShadow_FaceClip(Vector3d light, float radius, int face, Matrix4x4 *out)
{
    if (!out || face < 0 || face >= POINT_SHADOW_FACES || !isfinite(radius) || radius <= POINT_SHADOW_NEAR ||
        !isfinite(light.x) || !isfinite(light.y) || !isfinite(light.z))
    {
        return false;
    }
    const Vector3d r = FaceAxis(face, 0);
    const Vector3d u = FaceAxis(face, 1);
    const Vector3d f = FaceAxis(face, 2);
    const float k = FaceClipScale();
    // Perspective depth with w = the distance along the face's forward axis: z clip = A w + B, mapping the near plane to -1
    // and the radius to 1 after the divide.
    const float a = (radius + POINT_SHADOW_NEAR) / (radius - POINT_SHADOW_NEAR);
    const float b = -2.0f * radius * POINT_SHADOW_NEAR / (radius - POINT_SHADOW_NEAR);
    const float rc = VectorDot_3d(r, light);
    const float uc = VectorDot_3d(u, light);
    const float fc = VectorDot_3d(f, light);
    *out = MatrixFromRows((PointShadowRow){k * r.x, k * r.y, k * r.z, -k * rc},
                          (PointShadowRow){k * u.x, k * u.y, k * u.z, -k * uc},
                          (PointShadowRow){a * f.x, a * f.y, a * f.z, (-a * fc) + b},
                          (PointShadowRow){f.x, f.y, f.z, -fc});
    return true;
}

Vector2d PointShadow_FaceOrigin(int slot, int face)
{
    return (Vector2d){(float)(POINT_SHADOW_FACE_SIZE * (face % POINT_SHADOW_FACES_ACROSS)),
                      (float)((POINT_SHADOW_FACE_SIZE * POINT_SHADOW_FACES_DOWN * slot) +
                              (POINT_SHADOW_FACE_SIZE * (face / POINT_SHADOW_FACES_ACROSS)))};
}

bool PointShadow_SphereTouchesFace(Vector3d light, float radius, int face, Vector3d centre, float reach)
{
    if (face < 0 || face >= POINT_SHADOW_FACES)
    {
        return false;
    }
    const Vector3d d = VectorDiff_3d(centre, light);
    // Wholly beyond the light's radius.
    if (VectorDot_3d(d, d) > (radius + reach) * (radius + reach))
    {
        return false;
    }
    // The pyramid's four side planes, each with an inward unit normal (forward plus or minus right or up, over root 2). The
    // sphere misses the face when it lies wholly on the outer side of any one. (The apex plane is not needed: the four
    // planes already bound the pyramid, and every point behind the face is outside at least one of them.)
    const float right = VectorDot_3d(d, FaceAxis(face, 0));
    const float up = VectorDot_3d(d, FaceAxis(face, 1));
    const float forward = VectorDot_3d(d, FaceAxis(face, 2));
    const float limit = -reach / POINT_SHADOW_ROOT_HALF; // Distance in (forward +- axis) units
    return (forward + right) >= limit && (forward - right) >= limit && (forward + up) >= limit && (forward - up) >= limit;
}

bool PointShadow_Lookup(Vector3d light, float radius, Vector3d point, int *face, Vector2d *texel, float *depth)
{
    const Vector3d d = VectorDiff_3d(point, light);
    // The face by the major axis of the offset, in the order +X, -X, +Y, -Y, +Z, -Z (a tie goes to the earlier axis).
    const float ax = fabsf(d.x);
    const float ay = fabsf(d.y);
    const float az = fabsf(d.z);
    int picked;
    if (ax >= ay && ax >= az)
    {
        picked = d.x >= 0.0f ? 0 : 1;
    }
    else if (ay >= az)
    {
        picked = d.y >= 0.0f ? 2 : 3;
    }
    else
    {
        picked = d.z >= 0.0f ? 4 : 5;
    }
    const float z = VectorDot_3d(d, FaceAxis(picked, 2));
    if (z <= POINT_SHADOW_NEAR || z >= radius)
    {
        return false;
    }
    const float k = FaceClipScale();
    if (face)
    {
        *face = picked;
    }
    if (texel)
    {
        *texel = (Vector2d){((VectorDot_3d(d, FaceAxis(picked, 0)) / z * k * 0.5f) + 0.5f) * (float)POINT_SHADOW_FACE_SIZE,
                            ((VectorDot_3d(d, FaceAxis(picked, 1)) / z * k * 0.5f) + 0.5f) * (float)POINT_SHADOW_FACE_SIZE};
    }
    if (depth)
    {
        *depth = z;
    }
    return true;
}

// A deterministic spread in 0 .. 1 for the self-check's sample points (no random generator needed).
static float VerifyFraction(int index, int salt)
{
    float value = sinf((float)((index * 12.9898f) + (salt * 78.233f))) * 43758.5453f;
    return value - floorf(value);
}

float PointShadow_Verify(void)
{
    float worst = 0.0f;
    int failed = 0;
    const Vector3d light = {3.0f, -2.0f, 1.5f};
    const float radius = 20.0f;

    // The table: forwards follow the contract order, axes are orthonormal and right x up = +-forward.
    static const float expected_forward[POINT_SHADOW_FACES][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                                                 {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    for (int face = 0; face < POINT_SHADOW_FACES; face++)
    {
        const Vector3d r = FaceAxis(face, 0);
        const Vector3d u = FaceAxis(face, 1);
        const Vector3d f = FaceAxis(face, 2);
        const float err = fabsf(f.x - expected_forward[face][0]) + fabsf(f.y - expected_forward[face][1]) +
                          fabsf(f.z - expected_forward[face][2]) + fabsf(VectorDot_3d(r, u)) +
                          fabsf(VectorDot_3d(r, f)) + fabsf(VectorDot_3d(u, f)) + fabsf(VectorDot_3d(r, r) - 1.0f) +
                          fabsf(VectorDot_3d(u, u) - 1.0f) + fabsf(VectorDot_3d(f, f) - 1.0f);
        if (err > 1e-5f)
        {
            failed++;
        }
    }
    // The constants multiply out.
    if (POINT_SHADOW_ATLAS_WIDTH != 3 * POINT_SHADOW_FACE_SIZE ||
        POINT_SHADOW_ATLAS_HEIGHT != 2 * POINT_SHADOW_FACE_SIZE * POINT_SHADOW_MAX_LIGHTS ||
        POINT_SHADOW_FACES != POINT_SHADOW_FACES_ACROSS * POINT_SHADOW_FACES_DOWN)
    {
        failed++;
    }

    // The clip transform and the lookup agree on the texel and on the depth, and texels stay inside the guard band.
    float worst_texel = 0.0f;
    float worst_depth = 0.0f;
    for (int face = 0; face < POINT_SHADOW_FACES; face++)
    {
        Matrix4x4 clip;
        if (!PointShadow_FaceClip(light, radius, face, &clip))
        {
            failed++;
            continue;
        }
        const Vector3d r = FaceAxis(face, 0);
        const Vector3d u = FaceAxis(face, 1);
        const Vector3d f = FaceAxis(face, 2);
        for (int i = 0; i < 64; i++)
        {
            // A point inside the face's pyramid: forward distance, then sideways fractions of it within +-1.
            const float z = POINT_SHADOW_NEAR + 0.5f + (VerifyFraction(i, face) * (radius - POINT_SHADOW_NEAR - 1.0f));
            const float sr = ((VerifyFraction(i, face + 10) * 2.0f) - 1.0f) * z;
            const float su = ((VerifyFraction(i, face + 20) * 2.0f) - 1.0f) * z;
            const Vector3d point = VectorSum_3d(light, VectorSum_3d(VectorScale_3d(f, z),
                                                                    VectorSum_3d(VectorScale_3d(r, sr), VectorScale_3d(u, su))));
            const Vector4d c = Matrix4x4_MultiplyVector(clip, (Vector4d){point.x, point.y, point.z, 1.0f});
            int looked_face = -1;
            Vector2d texel = {0.0f, 0.0f};
            float depth = 0.0f;
            // On the diagonal a tie may pick another face; only compare when the lookup picks this one.
            if (!PointShadow_Lookup(light, radius, point, &looked_face, &texel, &depth) || looked_face != face)
            {
                continue;
            }
            const float tx = ((c.x / c.w) * 0.5f + 0.5f) * (float)POINT_SHADOW_FACE_SIZE;
            const float ty = ((c.y / c.w) * 0.5f + 0.5f) * (float)POINT_SHADOW_FACE_SIZE;
            worst_texel = fmaxf(worst_texel, fmaxf(fabsf(tx - texel.x), fabsf(ty - texel.y)));
            if (texel.x < (float)POINT_SHADOW_GUARD_TEXELS - 0.01f ||
                texel.x > (float)(POINT_SHADOW_FACE_SIZE - POINT_SHADOW_GUARD_TEXELS) + 0.01f ||
                texel.y < (float)POINT_SHADOW_GUARD_TEXELS - 0.01f ||
                texel.y > (float)(POINT_SHADOW_FACE_SIZE - POINT_SHADOW_GUARD_TEXELS) + 0.01f)
            {
                failed++;
            }
            // The shader's linearisation of the window depth must give the forward distance back.
            const float window = ((c.z / c.w) * 0.5f) + 0.5f;
            const float ndc = (2.0f * window) - 1.0f;
            const float recovered = 2.0f * radius * POINT_SHADOW_NEAR /
                                    ((radius + POINT_SHADOW_NEAR) - (ndc * (radius - POINT_SHADOW_NEAR)));
            worst_depth = fmaxf(worst_depth, fabsf(recovered - depth));
        }
    }
    if (worst_texel > 0.01f || worst_depth > radius * 1e-3f)
    {
        failed++;
    }
    worst = fmaxf(worst_texel, worst_depth);

    // The culling test never says no to a sphere whose centre is in the face (brute force: a centre inside always touches),
    // and says no to a sphere well behind the light or beyond the radius.
    for (int face = 0; face < POINT_SHADOW_FACES; face++)
    {
        const Vector3d r = FaceAxis(face, 0);
        const Vector3d u = FaceAxis(face, 1);
        const Vector3d f = FaceAxis(face, 2);
        for (int i = 0; i < 32; i++)
        {
            // Kept within radius / sqrt(3) so the corner of the pyramid at that depth is still inside the light's radius.
            const float z = 0.5f + (VerifyFraction(i, face + 30) * ((radius / 1.8f) - 0.5f));
            const Vector3d inside = VectorSum_3d(
                light, VectorSum_3d(VectorScale_3d(f, z),
                                    VectorSum_3d(VectorScale_3d(r, ((VerifyFraction(i, face + 40) * 2.0f) - 1.0f) * z),
                                                 VectorScale_3d(u, ((VerifyFraction(i, face + 50) * 2.0f) - 1.0f) * z))));
            if (!PointShadow_SphereTouchesFace(light, radius, face, inside, 0.1f))
            {
                failed++;
            }
        }
        if (PointShadow_SphereTouchesFace(light, radius, face, VectorSum_3d(light, VectorScale_3d(f, -5.0f)), 1.0f) ||
            PointShadow_SphereTouchesFace(light, radius, face, VectorSum_3d(light, VectorScale_3d(f, radius + 5.0f)), 1.0f))
        {
            failed++;
        }
    }

    LOG_INFO("POINT SHADOW: clip vs lookup %.5f texel, depth %.5f units, %d check(s) failed\n", worst_texel, worst_depth, failed);
    if (failed > 0)
    {
        LOG_WARN("POINT SHADOW: %d other check(s) failed\n", failed);
        worst = fmaxf(worst, 1.0f);
    }
    else
    {
        LOG_INFO("POINT SHADOW: 0 other check(s) failed\n");
    }
    return worst;
}
