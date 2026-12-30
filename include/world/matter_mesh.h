/**********************************************************************************************
*
MATTER MESH MODULE
*
A matter body (entities/matter.h) is drawn from its grid's merged quads (MatterGrid_UpdateQuads), thousands of triangles for
a big body. Building and uploading them every frame in every pass (the colour pass, the sun's shadow map, each face of a
point light's atlas) was most of the 3D view's cost, so each body keeps a RETAINED mesh (system/gfx3d.h, Gfx3dMesh, held
in world/mesh_cache.h): its triangles in the body's own space, built and uploaded once and again only when the grid's cells,
the body's palette looks, its fill colour or the grid's size or origin change. Drawing it is then one matrix (the body's pose)
and a few draw calls, in the colour pass and in both shadow passes alike.
*
Cell quads in the body's space come from MatterRectCorners, which the cells gizmo and the world volume use in the renderer too.
*
**********************************************************************************************/
#ifndef MATTER_MESH_H
#define MATTER_MESH_H
#include "entities/matter.h"
#include "math/cvectors3d.h"
#include "physics/body3d.h"
#include "physics/matter_grid.h"
// The corners of a face's rectangle, in order, as (u, v) offsets on the face's two in-plane axes (scaled by a quad's size in
// cells): the texture coordinates of a quad count the same way.
extern const int kMatterCornerU[4];
extern const int kMatterCornerV[4];
// The corners of a rectangle of exposed faces looking along `direction` (0 .. MATTER_FACE_DIRECTIONS - 1), starting at `cell`
// and spanning size_u x size_v cells on the direction's in-plane axes (one cell face for 1 x 1, a merged MatterQuad
// otherwise). Each corner is a point in the body's axes (the grid origin plus the corner's cell position times the cell size)
// placed with `axes` (the body's rotation) and `position`; the normal is turned by `axes`. With position zero and the identity
// axes the result is in the body's own space, which is what a retained mesh holds.
void MatterRectCorners(Vector3d position, const MatterGrid *grid, const Basis3d *axes, int direction, const int cell[3],
                       int size_u, int size_v, Vector3d out_corners[4], Vector3d *out_normal);
// Draw `body`'s matter (`matter` is its MatterComponent, `grid` its cells) through its retained mesh, building or rebuilding
// the mesh first when anything it shows has changed. Inside a Gfx3d pass (a colour or a shadow pass).
void MatterMesh_Draw(const Body3d *body, MatterGrid *grid, const MatterComponent *matter);
#endif // MATTER_MESH_H
