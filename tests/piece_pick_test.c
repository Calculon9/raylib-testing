// Headless check of the 2D piece pick (world/piece_pick.c): which collider piece of a 2D body is under a screen pixel, as
// the body is drawn. No camera, window or universe is involved: the matrices are built here.
//   - A flat body (an affine ground-to-pixel matrix): a pixel on a piece hits it, one beside it misses.
//   - A raised body (z > 0): hit where it is drawn (shifted up the screen by the height column), and also on its flat
//     ground outline, which the collider view draws on the ground.
//   - Overlapping pieces on the same plane tie on depth: the lowest index wins.
//   - A tilted (projective) view with walls: of two pieces under one pixel, the NEARER one wins, even with the higher index.
//   - A point behind the camera (negative w) hits nothing.
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_piece_pick; see tools/run_tests.ps1).
#include <stdio.h>
#include <string.h>
#include "physics/collider2d.h"
#include "world/piece_pick.h"

static int s_failures = 0;

// Count a failed check and say which.
static void Check(bool ok, const char *what)
{
    if (!ok)
    {
        printf("FAIL: %s\n", what);
        s_failures++;
    }
}

// A body at `anchor`, height `z`, unturned, whose collider is a box piece of half-extents `half` at each offset.
static void MakeBody(Body2d *body, Vector2d anchor, float z, const Vector2d *offsets, int count, Vector2d half)
{
    memset(body, 0, sizeof *body);
    body->anchor_position = anchor;
    body->local_axis_x = (Vector2d){1.0f, 0.0f};
    body->local_axis_y = (Vector2d){0.0f, 1.0f};
    body->z = z;
    for (int i = 0; i < count; i++)
    {
        body->collider.pieces[i] = (Piece2d){.shape = PIECE2D_BOX, .half_extents = half, .offset = offsets[i]};
    }
    body->collider.piece_count = count;
}

int main(void)
{
    // A flat top-down view: 10 pixels per world unit, the origin at pixel (100, 100), y down on screen. Height raises a
    // point 10 pixels per unit up the screen.
    const Matrix3x3 flat = {{10.0f, 0.0f, 0.0f}, {0.0f, 10.0f, 0.0f}, {100.0f, 100.0f, 1.0f}};
    const Vector3d flat_up = {0.0f, -10.0f, 0.0f};
    Body2d body;
    const Vector2d one_piece[1] = {{0.0f, 0.0f}};
    MakeBody(&body, (Vector2d){0.0f, 0.0f}, 0.0f, one_piece, 1, (Vector2d){2.0f, 2.0f});
    float depth = 0.0f;
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){105.0f, 105.0f}, &depth) == 0 && depth == 1.0f,
          "a pixel inside the piece hits it (depth 1 under an affine matrix)");
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){130.0f, 105.0f}, NULL) == -1,
          "a pixel beside the piece misses");

    // Raised by 2: drawn 20 pixels higher on screen (y = 80 .. 120 centred on 80), the outline still on the ground.
    MakeBody(&body, (Vector2d){0.0f, 0.0f}, 2.0f, one_piece, 1, (Vector2d){2.0f, 2.0f});
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){100.0f, 70.0f}, NULL) == 0,
          "a raised body is hit where it is drawn (up the screen)");
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){100.0f, 115.0f}, NULL) == 0,
          "a raised body's flat ground outline is hit too");
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){100.0f, 45.0f}, NULL) == -1,
          "above the raised drawing misses");

    // Two pieces overlapping in plan, same plane: equal depth, the lowest index wins in the overlap.
    const Vector2d two_pieces[2] = {{-0.5f, 0.0f}, {0.5f, 0.0f}};
    MakeBody(&body, (Vector2d){0.0f, 0.0f}, 0.0f, two_pieces, 2, (Vector2d){1.0f, 1.0f});
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){100.0f, 100.0f}, NULL) == 0,
          "overlapping pieces on one plane: the lowest index wins");
    Check(PiecePick_Body2d(&body, flat, flat_up, 0.0f, (Vector2d){115.0f, 100.0f}, NULL) == 1,
          "outside the overlap, the piece that holds the pixel wins");

    // A tilted view: columns (50, 0, 0), (0, 35, 0.05), translation (0, 300, 1), so w = 1 + 0.05 y (further up the
    // ground = larger y = smaller on screen) and a unit of height raises 50 pixels (up column (0, -50, 0)).
    const Matrix3x3 tilted = {{50.0f, 0.0f, 0.0f}, {0.0f, 35.0f, 0.05f}, {0.0f, 300.0f, 1.0f}};
    const Vector3d tilted_up = {0.0f, -50.0f, 0.0f};
    // Piece 0 is FAR (y 2 .. 3), piece 1 NEAR (y 0 .. 1); both 3 units tall. The near piece's front wall (y = 0, which
    // spans screen y 300 up to 150) covers pixel (0, 211), where the far piece's roof is drawn too.
    MakeBody(&body, (Vector2d){0.0f, 0.0f}, 0.0f, (const Vector2d[2]){{0.0f, 2.5f}, {0.0f, 0.5f}}, 2, (Vector2d){0.5f, 0.5f});
    const Vector2d probe = {0.0f, 211.0f};
    Vector2d far_corners[4] = {{-0.5f, 2.0f}, {0.5f, 2.0f}, {0.5f, 3.0f}, {-0.5f, 3.0f}};
    Check(PiecePick_HitsPrism(far_corners, 4, tilted, tilted_up, 0.0f, 3.0f, probe, NULL),
          "the far piece's roof is under the probe pixel (so there are two candidates)");
    Check(PiecePick_Body2d(&body, tilted, tilted_up, 3.0f, probe, &depth) == 1 && depth < 1.1f,
          "of two pieces under one pixel the nearer wins, even with the higher index");
    Check(PiecePick_Body2d(&body, tilted, tilted_up, 3.0f, (Vector2d){700.0f, 211.0f}, NULL) == -1,
          "a pixel off every roof and wall misses");

    // Behind the camera: a matrix that makes w negative over the piece cannot be hit.
    const Matrix3x3 behind = {{10.0f, 0.0f, 0.0f}, {0.0f, 10.0f, 0.0f}, {100.0f, 100.0f, -1.0f}};
    MakeBody(&body, (Vector2d){0.0f, 0.0f}, 0.0f, one_piece, 1, (Vector2d){2.0f, 2.0f});
    Check(PiecePick_Body2d(&body, behind, flat_up, 0.0f, (Vector2d){105.0f, 105.0f}, NULL) == -1,
          "a piece behind the camera is never hit");

    printf("%s (%d failures)\n", s_failures == 0 ? "ALL PASSED" : "FAILED", s_failures);
    return s_failures == 0 ? 0 : 1;
}
