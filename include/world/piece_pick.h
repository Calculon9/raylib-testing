/**********************************************************************************************
*
PIECE PICK MODULE (the 2D half of "which collider piece is under the pointer")
*
A 2D body is drawn through a 3x3 matrix (ResolveWorldToPixelMatrix) that maps its world's ground plane to the screen,
raised by the body's height z (MatrixRaise_3x3) and, under the tilted camera, extruded into walls. So a piece is picked where it
is DRAWN: its outline as a prism, from the body's base z up to z + the wall height, projected with those same matrices.
Each face the pixel lies on gives a depth (the matrix's w, smaller = nearer) and the nearest piece wins, as a ray cast
returns the first piece it enters. A 3D body's pieces are picked by World3d_RayCastPieces; Target_PickPieceAtPixel
(world/target_resolver.h) is the one entry that chooses between the two, so callers never ask which kind a body is.
*
This module is pure maths over the matrices it is given (no camera, universe or window), so it is tested headlessly.
*
**********************************************************************************************/
#ifndef PIECE_PICK_H
#define PIECE_PICK_H

#include <stdbool.h>
#include "math/cvectors2d.h"
#include "physics/body2d.h"

// Whether `pixel` lies on the prism of the polygon `corners` (`count` >= 3, world-local) standing at height `z` with
// straight walls up to z + `wall_height` (0 = a flat polygon at z). `matrix` maps the world's ground plane to pixels and
// `up_column` is the pixel column of one unit of height (HeightColumnForDrawing). The faces tested are the top (or the
// flat polygon) and, when `wall_height` > 0, every wall. When the pixel is on the prism, *out_depth receives the depth of
// the nearest face hit (the matrix's w there; may be NULL).
bool PiecePick_HitsPrism(const Vector2d *corners, int count, Matrix3x3 matrix, Vector3d up_column, float z,
                         float wall_height, Vector2d pixel, float *out_depth);

// The index of the collider piece of `body` under `pixel` (the nearest hit; the lowest index on a tie), or -1 when the
// pixel is on none. Each piece is tested as a prism (PiecePick_HitsPrism) raised by the body's z with walls of
// `wall_height` (pass 0 for a body drawn flat, e.g. under a top-down camera or with a sprite). The collider's outlines are
// also drawn flat on the ground, so a raised body's ground outline counts as a hit too. *out_depth as above (may be NULL).
int PiecePick_Body2d(const Body2d *body, Matrix3x3 matrix, Vector3d up_column, float wall_height, Vector2d pixel,
                     float *out_depth);

#endif // PIECE_PICK_H
