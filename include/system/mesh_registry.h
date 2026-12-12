/**********************************************************************************************
*
MESH REGISTRY MODULE
*
Engine-owned store of render meshes read from Wavefront OBJ files (with their MTL materials), the 3D counterpart of
the texture registry: a path is loaded at most once and handed back as a MeshId handle, so a component holds only the
handle and is a flat, memcpy-safe POD. The OBJ and MTL files are parsed here, with the C standard library only; a
material's texture goes through the texture registry, which owns it.
*
A mesh is a list of triangles (three MeshVertex each, not indexed) in the file's own axes and units, split into parts:
one run of triangles per material (`usemtl`), each with its texture (or none) and its diffuse colour. Faces with more
than three corners are split into a fan of triangles; a face without normals gets its flat normal; a face without
texture coordinates gets (0, 0). Texture coordinates are flipped in v (OBJ puts v = 0 at the bottom of the image, the
texture registry's images start at the top).
*
Supported OBJ lines: v, vt, vn, f (v, v/t, v//n and v/t/n, negative indices relative to the end), usemtl, mtllib. Any
other line (o, g, s, comments) is ignored. Supported MTL lines: newmtl, Kd, d, map_Kd. Paths in mtllib and map_Kd are
relative to the file that names them.
*
OWNERSHIP (per OWNERSHIP.md): the registry is the SOLE owner of every mesh's vertex and part arrays. All of them are
freed in MeshRegistry_Shutdown, and nowhere else. MeshRegistry_Get hands out borrowed pointers into them, valid until
shutdown (the arrays never move once loaded).
*
**********************************************************************************************/
#ifndef MESH_REGISTRY_H
#define MESH_REGISTRY_H

#include <stdbool.h>
#include <stdint.h>

#include "common/common.h"           // ColourRgba
#include "math/cvectors3d.h"         // Vector3d
#include "system/texture_registry.h" // TextureId, TEXTURE_REGISTRY_PATH_MAX

// Opaque handle into the mesh registry: a dense 1-based index, as TextureId (meshes are never released mid-session).
typedef uint32_t MeshId;

// Reserved "no mesh" sentinel, zero so a zeroed field means "unset".
#define INVALID_MESH_ID ((MeshId)0)

// Longest mesh path the registry stores inline (the same budget as a texture path).
#define MESH_REGISTRY_PATH_MAX TEXTURE_REGISTRY_PATH_MAX

// One corner of a triangle, in the file's own axes and units.
typedef struct MeshVertex
{
    Vector3d position;
    Vector3d normal; // Unit length
    Vector2d uv;     // Texture coordinate (v already flipped to the image's top-down rows)
} MeshVertex;

// A run of triangles drawn with one material.
typedef struct MeshPart
{
    int first_vertex;  // Index of the part's first vertex in RenderMesh.vertices
    int vertex_count;  // A multiple of three
    TextureId texture; // Its material's map_Kd, or INVALID_TEXTURE_ID
    ColourRgba colour; // Its material's Kd and d (white when the part has no material)
} MeshPart;

// A loaded mesh. Every pointer is borrowed from the registry (see OWNERSHIP above).
typedef struct RenderMesh
{
    const MeshVertex *vertices;
    int vertex_count;
    const MeshPart *parts;
    int part_count;
    Vector3d bounds_min; // The smallest box round every vertex, in the file's axes
    Vector3d bounds_max;
} RenderMesh;

// Load-once accessor: the existing id when `path` is already loaded, otherwise the OBJ (and its MTL) is read, stored
// and given a new id. INVALID_MESH_ID (with LOG_ERROR) for a NULL or empty path, a file that cannot be read, or one with
// no triangles. A path that failed is tried again on the next call (nothing is stored for it).
MeshId MeshRegistry_LoadOrGet(const char *path);

// The mesh `id` names, into *out. False (and *out untouched) for INVALID_MESH_ID or an unknown id.
bool MeshRegistry_Get(MeshId id, RenderMesh *out);

// The load path recorded for `id`, or NULL for INVALID_MESH_ID or an unknown id. Borrowed: valid until the registry
// grows or shuts down, so copy it if it must be kept.
const char *MeshRegistry_GetPath(MeshId id);

// Free every mesh and the registry's own storage. Idempotent; the only place mesh memory is released.
void MeshRegistry_Shutdown(void);

#endif // MESH_REGISTRY_H
