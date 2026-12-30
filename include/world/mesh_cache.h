/**********************************************************************************************
*
MESH CACHE MODULE
*
The retained meshes (system/gfx3d.h, Gfx3dMesh) of the 3D view, one per thing drawn from a mesh: a matter body, a body's
piece. Each is found by a key (its kind and ids) and remembers the SOURCE it was built from, a block of bytes the caller
fills with everything the mesh shows: the cache compares it with the last one and tells the caller to rebuild only when it
differs. Drawing it is then one matrix and a few draw calls in every pass (system/gfx3d.h).
*
A mesh that has not been asked for in MESH_CACHE_KEEP_FRAMES frames is freed (a body that was deleted or left the view), so
nothing needs telling when a body goes.
*
**********************************************************************************************/
#ifndef MESH_CACHE_H
#define MESH_CACHE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "system/gfx3d.h"
// What a cached mesh is of (the first part of its key). Never 0.
typedef enum MeshKind
{
    MESH_KIND_MATTER = 1, // A matter body's cells (id: the matter grid; sub: 0)
    MESH_KIND_PIECE,      // A solid piece of a 3D body (id: the body; sub: the piece's index)
} MeshKind;
// The key of the mesh of `kind` for `id` and `sub`.
uint64_t MeshCache_Key(MeshKind kind, uint32_t id, uint32_t sub);
// The mesh of `key`, made (empty) when there is none. `*out_stale` is true when the caller must now build it
// (Gfx3dMesh_Begin ... Gfx3dMesh_End): the mesh is new, or `source` (`source_bytes` bytes) is not the one it was last built
// from. The cache keeps a copy of `source`, so build from the new one at once. Compared byte by byte: zero the source first
// so that padding is the same each time. NULL when out of memory.
Gfx3dMesh *MeshCache_Acquire(uint64_t key, const void *source, size_t source_bytes, bool *out_stale);
// Count a frame (call once per frame of the 3D view, before its passes): meshes not asked for in MESH_CACHE_KEEP_FRAMES
// frames are freed.
void MeshCache_NextFrame(void);
// Free every mesh. Call before the window closes (the GPU buffers go with the graphics context).
void MeshCache_Shutdown(void);
#endif // MESH_CACHE_H
