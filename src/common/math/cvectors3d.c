/**********************************************************************************************
*
3D VECTOR MATHS MODULE (implementation)
*
See cvectors3d.h for the conventions (Z up, column-major Matrix4x4, Basis3d as the 3x3 linear matrix).
*
**********************************************************************************************/
#include "math/cvectors3d.h"

#include <math.h>

// Below this a length counts as zero; a determinant counts as zero below this times its columns' lengths multiplied
// (the inverses judge flatness relative to the matrix's own size).
#define CVECTORS3D_EPSILON 1e-8f

// ---- Vector3d --------------------------------------------------------------------------------------------------------

float VectorMagnitude_3d(Vector3d v)
{
    return sqrtf(VectorDot_3d(v, v));
}

Vector3d VectorNormalize_3d(Vector3d v)
{
    float length = VectorMagnitude_3d(v);
    return (length > 0.0001f) ? VectorScale_3d(v, 1.0f / length) : ZERO_VECTOR_3D;
}

// ---- Basis3d ---------------------------------------------------------------------------------------------------------

Vector3d Basis3d_MultiplyVector(Basis3d m, Vector3d v)
{
    // Columns weighted by the vector's components.
    return VectorSum_3d(VectorSum_3d(VectorScale_3d(m.basis_u, v.x), VectorScale_3d(m.basis_v, v.y)),
                        VectorScale_3d(m.basis_w, v.z));
}

Basis3d Basis3d_Multiply(Basis3d a, Basis3d b)
{
    // Each column of the product is A applied to the matching column of B.
    return (Basis3d){Basis3d_MultiplyVector(a, b.basis_u), Basis3d_MultiplyVector(a, b.basis_v),
                     Basis3d_MultiplyVector(a, b.basis_w)};
}

Basis3d Basis3d_Transpose(Basis3d m)
{
    return (Basis3d){(Vector3d){m.basis_u.x, m.basis_v.x, m.basis_w.x},
                     (Vector3d){m.basis_u.y, m.basis_v.y, m.basis_w.y},
                     (Vector3d){m.basis_u.z, m.basis_v.z, m.basis_w.z}};
}

Vector3d Basis3d_TransposeMultiplyVector(Basis3d m, Vector3d v)
{
    return (Vector3d){VectorDot_3d(m.basis_u, v), VectorDot_3d(m.basis_v, v), VectorDot_3d(m.basis_w, v)};
}

Basis3d Basis3d_Sum(Basis3d a, Basis3d b)
{
    return (Basis3d){VectorSum_3d(a.basis_u, b.basis_u), VectorSum_3d(a.basis_v, b.basis_v),
                     VectorSum_3d(a.basis_w, b.basis_w)};
}

Basis3d Basis3d_Scale(Basis3d a, float s)
{
    return (Basis3d){VectorScale_3d(a.basis_u, s), VectorScale_3d(a.basis_v, s), VectorScale_3d(a.basis_w, s)};
}

bool Basis3d_Invert(Basis3d m, Basis3d *out)
{
    // The inverse's rows are the cross products of pairs of columns over the determinant (the adjugate).
    Vector3d row1 = VectorCross_3d(m.basis_v, m.basis_w);
    Vector3d row2 = VectorCross_3d(m.basis_w, m.basis_u);
    Vector3d row3 = VectorCross_3d(m.basis_u, m.basis_v);
    float determinant = VectorDot_3d(m.basis_u, row1);
    // Singular when the columns are (nearly) flat, judged against their own size: |det| is at most the product of the
    // column lengths (equal when they are at right angles), so the ratio says how flat they are whatever the scale. A
    // fixed tolerance on |det| alone would refuse every small matrix, such as a light little body's inertia tensor
    // (a 0.03-radius ball of mass 0.01 has a determinant near 5e-17).
    const float column_product = VectorMagnitude_3d(m.basis_u) * VectorMagnitude_3d(m.basis_v) *
                                 VectorMagnitude_3d(m.basis_w);
    if (!out || !isfinite(determinant) || !(column_product > 0.0f) ||
        fabsf(determinant) < CVECTORS3D_EPSILON * column_product)
    {
        return false;
    }
    float scale = 1.0f / determinant;
    Basis3d rows = {VectorScale_3d(row1, scale), VectorScale_3d(row2, scale), VectorScale_3d(row3, scale)};
    *out = Basis3d_Transpose(rows); // Stored by columns
    return true;
}

// ---- Quaternion3d ------------------------------------------------------------------------------------------------------

Quaternion3d Quaternion_FromAxisAngle(Vector3d axis, float radians)
{
    Vector3d unit = VectorNormalize_3d(axis);
    float half_sine = sinf(radians * 0.5f);
    return (Quaternion3d){unit.x * half_sine, unit.y * half_sine, unit.z * half_sine, cosf(radians * 0.5f)};
}

Quaternion3d Quaternion_Multiply(Quaternion3d a, Quaternion3d b)
{
    return (Quaternion3d){a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quaternion3d Quaternion_Normalize(Quaternion3d q)
{
    float length = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (length < CVECTORS3D_EPSILON)
    {
        return IDENTITY_QUATERNION;
    }
    float scale = 1.0f / length;
    return (Quaternion3d){q.x * scale, q.y * scale, q.z * scale, q.w * scale};
}

Quaternion3d Quaternion_Conjugate(Quaternion3d q)
{
    return (Quaternion3d){-q.x, -q.y, -q.z, q.w};
}

Vector3d Quaternion_RotateVector(Quaternion3d q, Vector3d v)
{
    // v' = v + 2w (u x v) + 2 u x (u x v), with u the vector part: the expanded form of q v q*, without building the
    // product quaternions.
    Vector3d u = {q.x, q.y, q.z};
    Vector3d t = VectorScale_3d(VectorCross_3d(u, v), 2.0f);
    return VectorSum_3d(VectorSum_3d(v, VectorScale_3d(t, q.w)), VectorCross_3d(u, t));
}

Vector3d Quaternion_RotateVectorInverse(Quaternion3d q, Vector3d v)
{
    return Quaternion_RotateVector(Quaternion_Conjugate(q), v);
}

Basis3d Quaternion_ToBasis(Quaternion3d q)
{
    // The rotated axes are the matrix columns.
    return (Basis3d){Quaternion_RotateVector(q, (Vector3d){1, 0, 0}), Quaternion_RotateVector(q, (Vector3d){0, 1, 0}),
                     Quaternion_RotateVector(q, (Vector3d){0, 0, 1})};
}

Quaternion3d Quaternion_FromTurns(Vector3d turns)
{
    // Roll about x first, then pitch about y, then yaw about z: q = Rz * Ry * Rx (the rightmost applies first).
    Quaternion3d roll = Quaternion_FromAxisAngle((Vector3d){1, 0, 0}, turns.x);
    Quaternion3d pitch = Quaternion_FromAxisAngle((Vector3d){0, 1, 0}, turns.y);
    Quaternion3d yaw = Quaternion_FromAxisAngle((Vector3d){0, 0, 1}, turns.z);
    return Quaternion_Normalize(Quaternion_Multiply(yaw, Quaternion_Multiply(pitch, roll)));
}

Vector3d Quaternion_ToTurns(Quaternion3d q)
{
    // The standard z-y-x (yaw, pitch, roll) extraction. The pitch term is clamped so rounding just past +-1 (a body
    // pointing straight up or down) gives +-90 degrees instead of NaN; there roll and yaw share one axis and the split
    // between them is arbitrary, but they still rebuild the same orientation.
    float sin_pitch = 2.0f * (q.w * q.y - q.z * q.x);
    sin_pitch = (sin_pitch > 1.0f) ? 1.0f : (sin_pitch < -1.0f) ? -1.0f : sin_pitch;
    return (Vector3d){atan2f(2.0f * (q.w * q.x + q.y * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y)), asinf(sin_pitch),
                      atan2f(2.0f * (q.w * q.z + q.x * q.y), 1.0f - 2.0f * (q.y * q.y + q.z * q.z))};
}

Quaternion3d Quaternion_Integrate(Quaternion3d q, Vector3d omega, float dt)
{
    // dq/dt = 1/2 (omega, 0) * q for an angular velocity in world axes.
    Quaternion3d spin = Quaternion_Multiply((Quaternion3d){omega.x, omega.y, omega.z, 0.0f}, q);
    float half_dt = 0.5f * dt;
    return Quaternion_Normalize(
        (Quaternion3d){q.x + spin.x * half_dt, q.y + spin.y * half_dt, q.z + spin.z * half_dt, q.w + spin.w * half_dt});
}

// ---- Matrix4x4 -------------------------------------------------------------------------------------------------------

Vector4d Matrix4x4_MultiplyVector(Matrix4x4 m, Vector4d v)
{
    return (Vector4d){m.col1.x * v.x + m.col2.x * v.y + m.col3.x * v.z + m.col4.x * v.w,
                      m.col1.y * v.x + m.col2.y * v.y + m.col3.y * v.z + m.col4.y * v.w,
                      m.col1.z * v.x + m.col2.z * v.y + m.col3.z * v.z + m.col4.z * v.w,
                      m.col1.w * v.x + m.col2.w * v.y + m.col3.w * v.z + m.col4.w * v.w};
}

Matrix4x4 Matrix4x4_Multiply(Matrix4x4 a, Matrix4x4 b)
{
    // Each column of the product is A applied to the matching column of B.
    return (Matrix4x4){Matrix4x4_MultiplyVector(a, b.col1), Matrix4x4_MultiplyVector(a, b.col2),
                       Matrix4x4_MultiplyVector(a, b.col3), Matrix4x4_MultiplyVector(a, b.col4)};
}

Matrix4x4 Matrix4x4_FromBasisTranslation(Basis3d linear, Vector3d translation)
{
    return (Matrix4x4){(Vector4d){linear.basis_u.x, linear.basis_u.y, linear.basis_u.z, 0.0f},
                       (Vector4d){linear.basis_v.x, linear.basis_v.y, linear.basis_v.z, 0.0f},
                       (Vector4d){linear.basis_w.x, linear.basis_w.y, linear.basis_w.z, 0.0f},
                       (Vector4d){translation.x, translation.y, translation.z, 1.0f}};
}

bool Matrix4x4_Invert(Matrix4x4 m, Matrix4x4 *out)
{
    // Cofactor expansion on the flattened column-major array a[column * 4 + row], as in the classic MESA routine:
    // inverse = adjugate / determinant.
    const float a[16] = {m.col1.x, m.col1.y, m.col1.z, m.col1.w, m.col2.x, m.col2.y, m.col2.z, m.col2.w,
                         m.col3.x, m.col3.y, m.col3.z, m.col3.w, m.col4.x, m.col4.y, m.col4.z, m.col4.w};
    float inv[16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] +
             a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] -
             a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] +
             a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] -
              a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] -
             a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] +
             a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] -
             a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] +
              a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] +
             a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] -
             a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] +
              a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] -
              a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] -
             a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] +
             a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] -
              a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] +
              a[8] * a[1] * a[6] - a[8] * a[2] * a[5];

    float determinant = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    // Singular when the columns are (nearly) flat, judged against their own size, as in Basis3d_Invert: |det| is at
    // most the product of the column lengths (Hadamard's inequality), so a small or strongly scaled matrix (a little
    // world's placement, a long-range projection) is not refused just for being small.
    float column_product = 1.0f;
    for (int column = 0; column < 4; column++)
    {
        const float *c = &a[column * 4];
        column_product *= sqrtf((c[0] * c[0]) + (c[1] * c[1]) + (c[2] * c[2]) + (c[3] * c[3]));
    }
    if (!out || !isfinite(determinant) || !(column_product > 0.0f) ||
        fabsf(determinant) < CVECTORS3D_EPSILON * column_product)
    {
        return false;
    }
    float s = 1.0f / determinant;
    *out = (Matrix4x4){(Vector4d){inv[0] * s, inv[1] * s, inv[2] * s, inv[3] * s},
                       (Vector4d){inv[4] * s, inv[5] * s, inv[6] * s, inv[7] * s},
                       (Vector4d){inv[8] * s, inv[9] * s, inv[10] * s, inv[11] * s},
                       (Vector4d){inv[12] * s, inv[13] * s, inv[14] * s, inv[15] * s}};
    return true;
}

Vector3d Matrix4x4_TransformPoint(Matrix4x4 m, Vector3d p, float *out_w)
{
    Vector4d h = Matrix4x4_MultiplyVector(m, (Vector4d){p.x, p.y, p.z, 1.0f});
    if (out_w)
    {
        *out_w = h.w;
    }
    // The perspective divide; a w of (nearly) zero is left undivided so callers test *out_w rather than meet infinity.
    float inverse_w = (fabsf(h.w) > CVECTORS3D_EPSILON) ? 1.0f / h.w : 1.0f;
    return (Vector3d){h.x * inverse_w, h.y * inverse_w, h.z * inverse_w};
}

// ---- Rays and planes -------------------------------------------------------------------------------------------------

bool Ray3d_IntersectPlane(Ray3d ray, Plane3d plane, float *out_t)
{
    // Solve dot(n, origin + t direction) = distance for t; a ray parallel to the plane never meets it.
    float facing = VectorDot_3d(plane.normal, ray.direction);
    if (fabsf(facing) < CVECTORS3D_EPSILON)
    {
        return false;
    }
    float t = (plane.distance - VectorDot_3d(plane.normal, ray.origin)) / facing;
    if (t < 0.0f)
    {
        return false;
    }
    if (out_t)
    {
        *out_t = t;
    }
    return true;
}
