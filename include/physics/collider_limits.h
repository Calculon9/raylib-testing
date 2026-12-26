/**********************************************************************************************
*
COLLIDER LIMITS
*
Limits shared by every collider that is a group of PIECES (3D bodies and 2D entities).
*
**********************************************************************************************/
#ifndef COLLIDER_LIMITS_H
#define COLLIDER_LIMITS_H
// Most pieces a collider (2D or 3D) may have. BODY3D_MAX_PIECES aliases it.
#define MAX_COLLIDER_PIECES 8
// Outline width (line_width of a 2D entity or a 3D body), in screen pixels: the default hairline and the widest allowed.
#define OUTLINE_DEFAULT_LINE_WIDTH 2.0f
#define OUTLINE_MAX_LINE_WIDTH 32.0f
#endif
