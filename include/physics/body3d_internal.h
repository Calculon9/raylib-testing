/**********************************************************************************************
*
BODY 3D INTERNALS (private to body3d.c and body3d_convex.c)
*
What the two files of the 3D body module share: the convex store's entry point and mass properties (defined in
body3d_convex.c, used by Body3d_Make and Body3d_ScaleParams) and two small helpers. Not part of the public interface
(physics/body3d.h).
*
**********************************************************************************************/
#ifndef BODY3D_INTERNAL_H
#define BODY3D_INTERNAL_H
#include <math.h>
#include "physics/body3d.h"
#include "math/geometry.h" // ConvexHull_2dWith (the shared 2D polygon maths)

// Whether every component of v is finite.
static inline bool Vector3dIsFinite(Vector3d v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

// Most points ConvexHull2d takes: every piece's outline seen from above (the whole body's outline wraps them all).
#define HULL2D_MAX_POINTS (BODY3D_MAX_PIECES * BODY3D_MAX_OUTLINE_POINTS)
_Static_assert(HULL2D_MAX_POINTS <= CONVEX_HULL_MAX_POINTS, "geometry.c's hull must take every body outline");

// The convex hull of `count` points into `out` (counter-clockwise, no collinear corners), 0 for invalid input.
// geometry.c's monotone chain, with the tolerances this module has always used: turns at or below 1e-9 are collinear
// and only exact duplicates merge.
static inline int ConvexHull2d(const Vector2d *points, int count, Vector2d *out)
{
    return ConvexHull_2dWith(points, count, 1e-9f, 0.0f, out);
}

// Store a solid (its corners in `given`) and return its id: the same corners give the same id; BODY3D_NO_CONVEX when the
// corners span no volume or the store cannot grow. (Body3dConvex_FromPoints in body3d.h is the public form.)
Body3dConvexId Body3dConvex_Store(const Body3dConvex *given);

// Volume, centre of mass and inertia per unit mass (about the centre, in the solid's axes) of a stored solid. False for a
// solid with no volume.
bool Body3d_ConvexMassProperties(const Body3dConvex *convex, float *out_volume, Vector3d *out_centre,
                                 Basis3d *out_unit_inertia);

#endif // BODY3D_INTERNAL_H
