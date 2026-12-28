/**********************************************************************************************
*
MEMORY MANAGEMENT MODULE
*
**********************************************************************************************/
#ifndef CVECTORS2D_H
#define CVECTORS2D_H
#include "common/common.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define ZERO_VECTOR_2D (Vector2d){0, 0}
#define INFINITY_VECTOR_2D (Vector2d){INFINITY, INFINITY}
#define INFINITY_MATRIX_2x2 (Matrix2x2){INFINITY_VECTOR_2D, INFINITY_VECTOR_2D}
#define ZERO_VECTOR_3D (Vector3d){0, 0, 0}
#define INFINITY_VECTOR_3D (Vector3d){INFINITY, INFINITY, INFINITY}
#define INFINITY_MATRIX_3x3 (Matrix3x3){INFINITY_VECTOR_3D, INFINITY_VECTOR_3D, INFINITY_VECTOR_3D}
#define IDENTITY_MATRIX_2x2 (Matrix2x2){(Vector2d){1, 0}, (Vector2d){0, 1}}
#define IDENTITY_MATRIX_3x3 (Matrix3x3){(Vector3d){1, 0, 0}, (Vector3d){0, 1, 0}, (Vector3d){0, 0, 1}}
#define IDENTITY_BASIS_2D (Basis2d){(Vector2d){1, 0}, (Vector2d){0, 1}}
//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef struct Vector2d
{
    float x;
    float y;
} Vector2d;

typedef struct Basis2d
{
    Vector2d u; // The "x-ish/i-ish" step
    Vector2d v; // The "y-ish/j-ish" step
} Basis2d;

typedef struct Polar2d
{
    float magnitude;
    float radians;
} Polar2d;

typedef struct Transform2d
{
    Vector2d u;      // X-Axis basis
    Vector2d v;      // Y-Axis basis
    Vector2d origin; // The (0,0) point in local coordinates
} Transform2d;

typedef struct Frame2d
{
    Basis2d basis;
    Vector2d origin_in_parent;
    Vector2d local_min;
    Vector2d local_max;
} Frame2d;

typedef struct Vector3d
{
    float x;
    float y;
    float z;
} Vector3d;

typedef struct Basis3d
{
    Vector3d basis_u; // The "x-ish/i-ish" step
    Vector3d basis_v; // The "y-ish/j-ish" step
    Vector3d basis_w; // The "z-ish/k-ish" step
} Basis3d;

typedef struct Matrix3x3
{
    Vector3d col1; // BasisU.x, BasisU.y, 0 
    Vector3d col2; // BasisV.x, BasisV.y, 0
    Vector3d col3; // Trans.x, Trans.y, 1
} Matrix3x3;

typedef struct Matrix2x2
{
    Vector2d col1; // Row 1: BasisU.x, BasisV.x, Trans.x
    Vector2d col2;  // Row 2: BasisU.y, BasisV.y, Trans.y
} Matrix2x2;

// typedef struct Matrix2d {
//      DynamicArray *items; // The flat array of data
//      int cols;        // Number of columns
//      int rows;        // Number of rows
//  } Matrix2d;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

Vector2d VectorSumArray_2d(Vector2d *array, size_t count);
Vector2d VectorSum_2d(Vector2d a, Vector2d b);
static inline Vector2d VectorDiff_2d(Vector2d a, Vector2d b)
{
    return (Vector2d){a.x - b.x, a.y - b.y};
}
Vector2d VectorScale_2d(Vector2d vector, float scalar);
float VectorDistanceSquared_2d(Vector2d a, Vector2d b);
bool VectorWithinDistance_2d(Vector2d a, Vector2d b, float max_distance);
Polar2d PolarForm_2d(Vector2d vector);
float VectorMagnitude_2d(Vector2d vector);

// Normalize a 2D vector (returns unit vector in same direction)
// Returns zero vector if input has zero magnitude  
static inline Vector2d VectorNormalize_2d(Vector2d v)
{
    float mag = VectorMagnitude_2d(v);
    return (mag > 0.0001f) ? VectorScale_2d(v, 1.0f / mag) : (Vector2d){0.0f, 0.0f};
}

float VectorDot_2d(Vector2d a, Vector2d b);
float VectorCross_2d(Vector2d a, Vector2d b);
float VectorRadians_2d(Vector2d vector);
Vector2d VectorComponents_2d(float magnitude, float radians);
Vector3d VectorSumArray_3d(Vector3d *array, size_t count);
Vector2d VectorMultiply_2d(Vector2d a, Vector2d b);
// The smaller of a and b on each axis (with VectorMax_2d, the corners of a box round points).
static inline Vector2d VectorMin_2d(Vector2d a, Vector2d b)
{
    return (Vector2d){fminf(a.x, b.x), fminf(a.y, b.y)};
}
// The larger of a and b on each axis.
static inline Vector2d VectorMax_2d(Vector2d a, Vector2d b)
{
    return (Vector2d){fmaxf(a.x, b.x), fmaxf(a.y, b.y)};
}
// The point a fraction t of the way from a to b (t 0 gives a, 1 gives b; outside 0 .. 1 it carries on along the line).
static inline Vector2d VectorLerp_2d(Vector2d a, Vector2d b, float t)
{
    return (Vector2d){a.x + ((b.x - a.x) * t), a.y + ((b.y - a.y) * t)};
}

Matrix3x3 MatrixMultiply_3x3_3x3(Matrix3x3 A, Matrix3x3 B);
Matrix3x3 MatrixInvert_3x3(Matrix3x3 M);
// `matrix` (a world-to-pixel matrix) raised by `height` along `up_column` (the pixel step of one unit up, Vector3d with
// the homogeneous w in z; zero under a flat camera): points on the ground then land where points `height` up would.
Matrix3x3 MatrixRaise_3x3(Matrix3x3 matrix, Vector3d up_column, float height);
// Transform a point by a 3x3 matrix. An affine matrix (bottom row 0, 0, k) behaves exactly as it
// always has: the result is just the first two rows. A PROJECTIVE matrix (a non-zero bottom row
// entry under the x or y column, e.g. a perspective ground camera) also divides by the homogeneous
// w, so parallel lines can converge toward a horizon. Points at or behind the w = 0 plane are
// clamped to a very large finite value (never NaN/inf) so callers' range and hit tests simply fail.
Vector2d MatrixMultiply_3x3_Vector2d(Matrix3x3 A, Vector2d v);

// True when `A` is projective (see above). Affine matrices return false.
bool MatrixIsProjective(Matrix3x3 A);

// Homogeneous w of point `v` under `A` (the bottom row dotted with (x, y, 1)). Always 1 for the
// affine matrices the engine builds. For a projective camera matrix it is the depth of the point
// measured in camera-distance units: > 0 in front of the camera, <= 0 on or behind it.
float MatrixW_3x3_Vector2d(Matrix3x3 A, Vector2d v);
Matrix2x2 MatrixMultiply_2x2_2x2(Matrix2x2 A, Matrix2x2 B);
#endif

