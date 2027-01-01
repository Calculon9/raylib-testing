/**********************************************************************************************
*
DRAW PRIMITIVES (PRIVATE)
*
* Helpers shared between the draw_primitives*.c files and nothing else. Include only from
* system/draw_primitives.c and system/draw_extrusion.c; everything public is in system/draw_primitives.h.
*
**********************************************************************************************/
#ifndef DRAW_PRIMITIVES_INTERNAL_H
#define DRAW_PRIMITIVES_INTERNAL_H

#include "math/cvectors2d.h"
#include "resources/texture_registry.h" // TextureId

// Submit one textured triangle given in PIXELS, flipped if needed so it is counter-clockwise on screen (y down) and
// survives face culling: callers' triangles can wind either way. Defined in draw_primitives.c, used by the extruded
// solid's flat-shaded textured faces in draw_extrusion.c.
void SubmitPixelTexturedTriangle(TextureId texture_id, Vector2d a, Vector2d b, Vector2d c, Vector2d uv_a,
                                 Vector2d uv_b, Vector2d uv_c, ColourRgba tint);

#endif
