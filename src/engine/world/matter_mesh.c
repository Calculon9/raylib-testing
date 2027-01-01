/**********************************************************************************************
 *
 * MATTER MESH MODULE (implementation)
 *
 * A matter body's mesh is one section per material, each quad two triangles in the body's own space, kept in the mesh cache
 * (world/mesh_cache.h) and rebuilt only when what it shows changes. See world/matter_mesh.h.
 *
 **********************************************************************************************/
#include "world/matter_mesh.h"
#include <string.h>
#include "system/gfx3d.h"
#include "resources/texture_registry.h"
#include "world/mesh_cache.h"
const int kMatterCornerU[4] = {0, 1, 1, 0};
const int kMatterCornerV[4] = {0, 0, 1, 1};
// Everything a matter mesh shows other than the cells' positions (which the grid's revision stands for). Zeroed before it
// is filled, as the mesh cache compares it byte by byte.
typedef struct MatterMeshSource
{
    unsigned int revision;
    float cell_size;
    Vector3d origin;
    ColourRgba fill;                         // The body's fill colour, which a look without a colour of its own uses
    int material_count;
    MatterLook looks[MATTER_MAX_MATERIALS];  // The palette's looks at build time
} MatterMeshSource;
void MatterRectCorners(Vector3d position, const MatterGrid *grid, const Basis3d *axes, int direction, const int cell[3],
                       int size_u, int size_v, Vector3d out_corners[4], Vector3d *out_normal)
{
    // Direction d faces along axis d / 2 (0 x, 1 y, 2 z), positive when d is even; u and v are the other two axes.
    const int axis = direction / 2;
    const float sign = (direction % 2 == 0) ? 1.0f : -1.0f;
    const int axis_u = (axis + 1) % 3;
    const int axis_v = (axis + 2) % 3;
    const float origin[3] = {grid->origin.x, grid->origin.y, grid->origin.z};
    // The normal in the body's axes, then in the world's.
    float local_normal[3] = {0.0f, 0.0f, 0.0f};
    local_normal[axis] = sign;
    *out_normal = Basis3d_MultiplyVector(*axes, (Vector3d){local_normal[0], local_normal[1], local_normal[2]});
    for (int k = 0; k < 4; k++)
    {
        // The corner in cell units: on the face's plane along its axis, at the quad's corner along the others.
        float point[3];
        point[axis] = (float)cell[axis] + (sign > 0.0f ? 1.0f : 0.0f);
        point[axis_u] = (float)(cell[axis_u] + (kMatterCornerU[k] * size_u));
        point[axis_v] = (float)(cell[axis_v] + (kMatterCornerV[k] * size_v));
        const Vector3d local = {origin[0] + (point[0] * grid->cell_size), origin[1] + (point[1] * grid->cell_size),
                                origin[2] + (point[2] * grid->cell_size)};
        out_corners[k] = VectorSum_3d(position, Basis3d_MultiplyVector(*axes, local));
    }
}
// What a mesh built now would be built from.
static MatterMeshSource SourceOf(const Body3d *body, const MatterGrid *grid, const MatterComponent *matter)
{
    MatterMeshSource source;
    memset(&source, 0, sizeof source); // Padding included: the cache compares the bytes
    source.revision = grid->revision;
    source.cell_size = grid->cell_size;
    source.origin = grid->origin;
    source.fill = body->fill_colour;
    source.material_count = matter->palette.count < MATTER_MAX_MATERIALS ? matter->palette.count : MATTER_MAX_MATERIALS;
    for (int m = 0; m < source.material_count; m++)
    {
        source.looks[m] = *MatterPalette_Look(&matter->palette, m + 1);
    }
    return source;
}
// Build the mesh from the grid's quads in the body's own space: one section per material (its texture and variety), each
// quad two triangles. A look without a colour (alpha 0) uses the body's fill colour.
static void BuildMesh(Gfx3dMesh *mesh, MatterGrid *grid, const MatterMeshSource *source)
{
    MatterGrid_UpdateQuads(grid);
    const Basis3d axes = IDENTITY_BASIS_3D;
    const int chunk_count = MatterGrid_ChunkCount(grid);
    Gfx3dMesh_Begin(mesh);
    for (int material = 1; material <= source->material_count; material++)
    {
        const MatterLook *look = &source->looks[material - 1];
        const TextureId texture = look->texture_id;
        const ColourRgba colour = look->colour.a > 0 ? look->colour : source->fill;
        TextureRegistry_EnableMipmaps(texture); // Once per texture: a far surface of tiny cells does not shimmer
        Gfx3dMesh_Section(mesh, texture, look->variety);
        for (int c = 0; c < chunk_count; c++)
        {
            int quad_count = 0;
            const MatterQuad *quads = MatterGrid_ChunkQuads(grid, c, &quad_count);
            for (int q = 0; q < quad_count; q++)
            {
                const MatterQuad *quad = &quads[q];
                // A material past the palette (never in a valid grid) draws as material 1.
                const int own = (quad->material >= 1 && quad->material <= source->material_count) ? quad->material : 1;
                if (own != material)
                {
                    continue;
                }
                const int cell[3] = {quad->x, quad->y, quad->z};
                const int axis = quad->direction / 2;
                const int axis_u = (axis + 1) % 3, axis_v = (axis + 2) % 3;
                Vector3d points[4];
                Vector3d normal;
                MatterRectCorners(ZERO_VECTOR_3D, grid, &axes, quad->direction, cell, quad->size_u, quad->size_v, points,
                                  &normal);
                // The texture coordinates run in cells on the quad's two in-plane axes (a quad from cell 37 three cells
                // wide runs 37 .. 40), so a one-cell texture repeats once per cell and the shader can tell the cells apart.
                Gfx3dVertex corners[4];
                for (int k = 0; k < 4; k++)
                {
                    const Vector2d uv = {(float)(cell[axis_u] + (kMatterCornerU[k] * quad->size_u)),
                                         (float)(cell[axis_v] + (kMatterCornerV[k] * quad->size_v))};
                    corners[k] = (Gfx3dVertex){points[k], normal, colour, uv};
                }
                Gfx3dMesh_AddTriangle(mesh, texture, &corners[0], &corners[1], &corners[2]);
                Gfx3dMesh_AddTriangle(mesh, texture, &corners[0], &corners[2], &corners[3]);
            }
        }
    }
    Gfx3dMesh_End(mesh);
}
void MatterMesh_Draw(const Body3d *body, MatterGrid *grid, const MatterComponent *matter)
{
    if (!body || !grid || !matter)
    {
        return;
    }
    const MatterMeshSource source = SourceOf(body, grid, matter);
    bool stale = false;
    Gfx3dMesh *mesh = MeshCache_Acquire(MeshCache_Key(MESH_KIND_MATTER, matter->grid, 0), &source, sizeof source, &stale);
    if (!mesh)
    {
        return;
    }
    if (stale)
    {
        BuildMesh(mesh, grid, &source);
    }
    Gfx3d_DrawMesh(mesh, Matrix4x4_FromBasisTranslation(Quaternion_ToBasis(body->orientation), body->position));
}
