/**********************************************************************************************
*
COLLIDER LIMITS
*
Limits shared by every collider that is a group of PIECES (3D bodies and 2D bodies; each has its own piece limit).
*
**********************************************************************************************/
#ifndef COLLIDER_LIMITS_H
#define COLLIDER_LIMITS_H
// Most pieces a 3D collider may have. BODY3D_MAX_PIECES aliases it.
#define MAX_COLLIDER_PIECES 8
// Most pieces a 2D collider may have. Higher than 3D so a toothed or bladed outline (a gear, a rotor) can be one piece per
// tooth or blade; a 2D piece is a flat polygon, cheaper to store and test than a 3D one.
#define COLLIDER2D_MAX_PIECES 16
// Most pieces any collider may have, 2D or 3D: how many piece chips the shared COLLIDER card holds.
#define COLLIDER_MAX_PIECES_ANY (COLLIDER2D_MAX_PIECES > MAX_COLLIDER_PIECES ? COLLIDER2D_MAX_PIECES : MAX_COLLIDER_PIECES)
// What a collider piece is for (Body3dPiece and Piece2d both carry one). An ORDINARY piece belongs to the body: it is saved,
// edited by hand and kept through a rebuild. The MATTER_HULL piece is the convex hull a matter body derives from its cells
// (MatterGrid_HullPiece, MatterBody2d_HullCollider): matter owns it, it is rewritten on every rebuild, never saved and not
// edited by hand. Zero is ordinary, so a piece made without a role is one.
typedef enum PieceRole
{
    PIECE_ROLE_ORDINARY = 0,
    PIECE_ROLE_MATTER_HULL
} PieceRole;
// Outline width (line_width of a 2D body or a 3D body), in screen pixels: the default hairline and the widest allowed.
#define OUTLINE_DEFAULT_LINE_WIDTH 2.0f
#define OUTLINE_MAX_LINE_WIDTH 32.0f
#endif
