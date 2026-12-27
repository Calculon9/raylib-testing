/**********************************************************************************************
*
PIECE PICK MODULE (implementation; see world/piece_pick.h)
*
**********************************************************************************************/
#include "world/piece_pick.h"

#include <float.h>
#include "math/geometry.h"    // IsPointInPolygon
#include "physics/collider2d.h" // Collider2d_WorldPiece

// A face nearer than this (the matrix's w) is on or behind the camera and cannot be hit.
#define PIECE_PICK_MIN_DEPTH 0.0001f

// `matrix` with every point raised by `height`: the translation column gains height * up_column (the same step as
// RaiseMatrix in draw_extrusion.c, repeated here so this module needs no drawing code and can be tested without it).
static Matrix3x3 RaisedMatrix(Matrix3x3 matrix, Vector3d up_column, float height)
{
    matrix.col3.x += up_column.x * height;
    matrix.col3.y += up_column.y * height;
    matrix.col3.z += up_column.z * height;
    return matrix;
}

// Whether `pixel` is on the flat polygon `corners` drawn at `height` through `matrix` (a cap of the prism). The pixel is
// taken back through the inverse of the raised matrix to the point of that plane under it, and tested against the
// polygon there; the depth is that point's w. A homogeneous pixel (x, y, 1) maps back to (q, 1) / w, so w = 1 / z of the
// inverse's result, which also tells a point behind the camera (w <= 0).
static bool HitsCap(const Vector2d *corners, int count, Matrix3x3 matrix, Vector3d up_column, float height,
                    Vector2d pixel, float *out_depth)
{
    const Matrix3x3 inverse = MatrixInvert_3x3(RaisedMatrix(matrix, up_column, height));
    const float x = (inverse.col1.x * pixel.x) + (inverse.col2.x * pixel.y) + inverse.col3.x;
    const float y = (inverse.col1.y * pixel.x) + (inverse.col2.y * pixel.y) + inverse.col3.y;
    const float z = (inverse.col1.z * pixel.x) + (inverse.col2.z * pixel.y) + inverse.col3.z;
    if (z <= 0.0f || (1.0f / z) < PIECE_PICK_MIN_DEPTH) // Singular matrix (all zero), or the plane is behind the camera
    {
        return false;
    }
    const Vector2d point = {x / z, y / z};
    if (!IsPointInPolygon(point, (Vector2d *)corners, ZERO_VECTOR_2D, count))
    {
        return false;
    }
    *out_depth = 1.0f / z;
    return true;
}

// Whether `pixel` is on the wall above the edge a-b (ground at `bottom`, roof at `top`, both raised matrices): the
// screen quad of its four corners. The depth is the average w of the corners. False when any corner is behind the camera.
static bool HitsWall(Vector2d a, Vector2d b, Matrix3x3 bottom, Matrix3x3 top, Vector2d pixel, float *out_depth)
{
    const Vector2d ground[2] = {a, b};
    Vector2d quad[4];
    float depth_sum = 0.0f;
    for (int i = 0; i < 2; i++)
    {
        const float bottom_w = MatrixW_3x3_Vector2d(bottom, ground[i]);
        const float top_w = MatrixW_3x3_Vector2d(top, ground[i]);
        if (bottom_w < PIECE_PICK_MIN_DEPTH || top_w < PIECE_PICK_MIN_DEPTH)
        {
            return false;
        }
        // Quad order a-bottom, b-bottom, b-top, a-top walks round the wall without crossing.
        quad[i] = MatrixMultiply_3x3_Vector2d(bottom, ground[i]);
        quad[3 - i] = MatrixMultiply_3x3_Vector2d(top, ground[i]);
        depth_sum += bottom_w + top_w;
    }
    if (!IsPointInPolygon(pixel, quad, ZERO_VECTOR_2D, 4))
    {
        return false;
    }
    *out_depth = depth_sum / 4.0f;
    return true;
}

bool PiecePick_HitsPrism(const Vector2d *corners, int count, Matrix3x3 matrix, Vector3d up_column, float z,
                         float wall_height, Vector2d pixel, float *out_depth)
{
    if (!corners || count < 3)
    {
        return false;
    }
    bool hit = false;
    float best = FLT_MAX;
    float depth = 0.0f;
    // The top face (the flat polygon itself when there are no walls).
    if (HitsCap(corners, count, matrix, up_column, z + wall_height, pixel, &depth))
    {
        hit = true;
        best = depth;
    }
    // The walls: only a body with height has them (the caller passes 0 where they are not drawn).
    if (wall_height > 0.0f)
    {
        const Matrix3x3 bottom = RaisedMatrix(matrix, up_column, z);
        const Matrix3x3 top = RaisedMatrix(matrix, up_column, z + wall_height);
        for (int i = 0; i < count; i++)
        {
            if (HitsWall(corners[i], corners[(i + 1) % count], bottom, top, pixel, &depth) && depth < best)
            {
                hit = true;
                best = depth;
            }
        }
    }
    if (hit && out_depth)
    {
        *out_depth = best;
    }
    return hit;
}

int PiecePick_Body2d(const Body2d *body, Matrix3x3 matrix, Vector3d up_column, float wall_height, Vector2d pixel,
                     float *out_depth)
{
    if (!body)
    {
        return -1;
    }
    int best_piece = -1;
    float best_depth = FLT_MAX;
    Vector2d corners[COLLIDER2D_MAX_PIECE_POINTS];
    for (int piece = 0; piece < body->collider.piece_count; piece++)
    {
        const int count = Collider2d_WorldPiece(body, piece, corners, COLLIDER2D_MAX_PIECE_POINTS);
        float depth = 0.0f;
        bool hit = PiecePick_HitsPrism(corners, count, matrix, up_column, body->z, wall_height, pixel, &depth);
        if (body->z > 0.0f)
        {
            // The collider's outline is drawn flat on the ground even when the body is raised: it counts as a hit too.
            float ground_depth = 0.0f;
            if (PiecePick_HitsPrism(corners, count, matrix, up_column, 0.0f, 0.0f, pixel, &ground_depth) &&
                (!hit || ground_depth < depth))
            {
                depth = ground_depth;
                hit = true;
            }
        }
        if (hit && depth < best_depth) // Strictly nearer, so the lowest index wins a tie
        {
            best_depth = depth;
            best_piece = piece;
        }
    }
    if (best_piece >= 0 && out_depth)
    {
        *out_depth = best_depth;
    }
    return best_piece;
}
