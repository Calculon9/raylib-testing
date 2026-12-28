/**********************************************************************************************
*
3D VECTOR MATHS MODULE
*
The 3D counterpart of cvectors2d.h, for the 3D engine (and anything 2D that needs a third axis). Conventions:
  - Z is up: a 3D point (x, y, z) is a 2D world point (x, y) at height z, so the two engines share their x and y.
  - Vector3d (cvectors2d.h) is a point or direction; Vector4d a homogeneous point (x, y, z, w).
  - Basis3d (cvectors2d.h) doubles as the 3x3 LINEAR matrix (rotation, inertia tensor): its three members are its columns.
    Matrix3x3 in cvectors2d.h is the 2D HOMOGENEOUS matrix and is not used for 3D.
  - Matrix4x4 is column-major (four column vectors) and multiplies column vectors on its right: M * v.
  - Quaternion3d (x, y, z, w) with w the scalar part; unit quaternions are rotations.
  - Angles are radians; rotations are counter-clockwise looking down the axis (right-handed).
No raylib types: backends convert where they hand matrices to the GPU.
*
**********************************************************************************************/
#ifndef CVECTORS3D_H
#define CVECTORS3D_H

#include <stdbool.h>
#include "math/cvectors2d.h" // Vector3d, Basis3d

typedef struct Vector4d
{
    float x;
    float y;
    float z;
    float w;
} Vector4d;

typedef struct Quaternion3d
{
    float x; // Vector part
    float y;
    float z;
    float w; // Scalar part
} Quaternion3d;

typedef struct Matrix4x4
{
    Vector4d col1;
    Vector4d col2;
    Vector4d col3;
    Vector4d col4; // Translation column for an affine matrix
} Matrix4x4;

// A ray: points origin + t * direction for t >= 0 (direction is a unit vector when built by the engine).
typedef struct Ray3d
{
    Vector3d origin;
    Vector3d direction;
} Ray3d;

// A plane: the points p with dot(normal, p) = distance (normal is a unit vector).
typedef struct Plane3d
{
    Vector3d normal;
    float distance;
} Plane3d;

#define IDENTITY_QUATERNION (Quaternion3d){0.0f, 0.0f, 0.0f, 1.0f}
#define IDENTITY_BASIS_3D (Basis3d){(Vector3d){1, 0, 0}, (Vector3d){0, 1, 0}, (Vector3d){0, 0, 1}}
#define IDENTITY_MATRIX_4x4                                                                                            \
    (Matrix4x4){(Vector4d){1, 0, 0, 0}, (Vector4d){0, 1, 0, 0}, (Vector4d){0, 0, 1, 0}, (Vector4d){0, 0, 0, 1}}
#define GROUND_PLANE_3D (Plane3d){(Vector3d){0.0f, 0.0f, 1.0f}, 0.0f} // z = 0

// ---- Vector3d (small, so inline) -------------------------------------------------------------------------------

// a + b.
static inline Vector3d VectorSum_3d(Vector3d a, Vector3d b)
{
    return (Vector3d){a.x + b.x, a.y + b.y, a.z + b.z};
}

// a - b.
static inline Vector3d VectorDiff_3d(Vector3d a, Vector3d b)
{
    return (Vector3d){a.x - b.x, a.y - b.y, a.z - b.z};
}

// v * scalar.
static inline Vector3d VectorScale_3d(Vector3d v, float scalar)
{
    return (Vector3d){v.x * scalar, v.y * scalar, v.z * scalar};
}

// The dot product of a and b.
static inline float VectorDot_3d(Vector3d a, Vector3d b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
// Component `axis` of v (0 x, 1 y, 2 z; anything else z), for code that works along one axis at a time.
static inline float VectorComponent_3d(Vector3d v, int axis)
{
    return (axis == 0) ? v.x : ((axis == 1) ? v.y : v.z);
}

// The smaller of a and b on each axis (with VectorMax_3d, the corners of a box round points).
static inline Vector3d VectorMin_3d(Vector3d a, Vector3d b)
{
    return (Vector3d){fminf(a.x, b.x), fminf(a.y, b.y), fminf(a.z, b.z)};
}
// The larger of a and b on each axis.
static inline Vector3d VectorMax_3d(Vector3d a, Vector3d b)
{
    return (Vector3d){fmaxf(a.x, b.x), fmaxf(a.y, b.y), fmaxf(a.z, b.z)};
}
// v without its part along the unit vector `unit` (v projected onto the plane at right angles to it).
static inline Vector3d VectorReject_3d(Vector3d v, Vector3d unit)
{
    return VectorDiff_3d(v, VectorScale_3d(unit, VectorDot_3d(v, unit)));
}
// The cross product a x b (right-handed: x cross y is z).
static inline Vector3d VectorCross_3d(Vector3d a, Vector3d b)
{
    return (Vector3d){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// The length of v.
float VectorMagnitude_3d(Vector3d v);

// v scaled to unit length; the zero vector when v is (nearly) zero.
Vector3d VectorNormalize_3d(Vector3d v);

// ---- Basis3d as a 3x3 linear matrix --------------------------------------------------------------------------------

// M * v.
Vector3d Basis3d_MultiplyVector(Basis3d m, Vector3d v);
// A * B (apply B, then A).
Basis3d Basis3d_Multiply(Basis3d a, Basis3d b);
// The transpose (the inverse of a rotation).
Basis3d Basis3d_Transpose(Basis3d m);
// The transpose times v: v measured along each of m's columns (v . u, v . v, v . w). For a rotation, v taken into its
// axes, without building the transpose.
Vector3d Basis3d_TransposeMultiplyVector(Basis3d m, Vector3d v);
// a + b and a * s, column by column.
Basis3d Basis3d_Sum(Basis3d a, Basis3d b);
Basis3d Basis3d_Scale(Basis3d a, float s);
// The inverse; false (and *out untouched) when m is singular.
bool Basis3d_Invert(Basis3d m, Basis3d *out);

// ---- Quaternion3d ----------------------------------------------------------------------------------------------------

// The rotation of `radians` about the unit vector `axis`.
Quaternion3d Quaternion_FromAxisAngle(Vector3d axis, float radians);
// a * b: rotate by b, then by a.
Quaternion3d Quaternion_Multiply(Quaternion3d a, Quaternion3d b);
// q scaled to unit length (identity for a zero quaternion).
Quaternion3d Quaternion_Normalize(Quaternion3d q);
// The inverse rotation of a unit quaternion.
Quaternion3d Quaternion_Conjugate(Quaternion3d q);
// v rotated by the unit quaternion q.
Vector3d Quaternion_RotateVector(Quaternion3d q, Vector3d v);
// v rotated back by the unit quaternion q (by its inverse, the conjugate): a world direction into q's own axes.
Vector3d Quaternion_RotateVectorInverse(Quaternion3d q, Vector3d v);
// The rotation matrix of the unit quaternion q (columns are the rotated x, y and z axes).
Basis3d Quaternion_ToBasis(Quaternion3d q);
// The rotation of turns about the fixed x, y and z axes (radians: roll x, then pitch y, then yaw z; z up), and back.
// ToTurns gives roll and yaw in -pi .. pi and pitch in -pi/2 .. pi/2, so FromTurns(ToTurns(q)) is q (or -q, the same
// rotation). For editing an orientation as three angles.
Quaternion3d Quaternion_FromTurns(Vector3d turns);
Vector3d Quaternion_ToTurns(Quaternion3d q);
// q advanced by angular velocity `omega` (radians per second, world axes) over `dt` seconds, renormalised: the
// standard first-order integration q' = q + dt/2 * (omega, 0) * q.
Quaternion3d Quaternion_Integrate(Quaternion3d q, Vector3d omega, float dt);

// ---- Matrix4x4 -----------------------------------------------------------------------------------------------------

// A * B (apply B, then A).
Matrix4x4 Matrix4x4_Multiply(Matrix4x4 a, Matrix4x4 b);
// M * v.
Vector4d Matrix4x4_MultiplyVector(Matrix4x4 m, Vector4d v);
// The affine matrix rotating/scaling by `linear` then translating by `translation`.
Matrix4x4 Matrix4x4_FromBasisTranslation(Basis3d linear, Vector3d translation);
// The inverse; false (and *out untouched) when m is singular.
bool Matrix4x4_Invert(Matrix4x4 m, Matrix4x4 *out);
// The point p transformed by m, divided by its w (*out_w receives w when not NULL; a w <= 0 means the point is behind
// a projective camera).
Vector3d Matrix4x4_TransformPoint(Matrix4x4 m, Vector3d p, float *out_w);

// ---- Rays and planes -----------------------------------------------------------------------------------------------

// Where `ray` meets `plane`: true with *out_t the distance along the ray (>= 0) when it hits in front of its origin.
bool Ray3d_IntersectPlane(Ray3d ray, Plane3d plane, float *out_t);
// The point at distance t along `ray`.
static inline Vector3d Ray3d_PointAt(Ray3d ray, float t)
{
    return VectorSum_3d(ray.origin, VectorScale_3d(ray.direction, t));
}

#endif // CVECTORS3D_H
