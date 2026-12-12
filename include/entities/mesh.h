#ifndef MESH_COMPONENT_H
#define MESH_COMPONENT_H

#include <stdbool.h>

#include "common/common.h"        // ColourRgba
#include "math/cvectors3d.h"      // Vector3d
#include "system/mesh_registry.h" // MeshId, MESH_REGISTRY_PATH_MAX

// Mesh component: a render mesh (an OBJ file, mesh_registry.h) drawn INSTEAD OF a 3D body's own shape. Only the look
// changes: the body still collides, weighs and casts its floor shadow as its sphere, box or hull, so that shape is the
// mesh's collision stand-in (fit its Size to the mesh). A BODY component (EntityComponent_AppliesTo).
//
// The mesh sits in the body's own axes: each vertex is turned from the file's axes into the engine's (`y_up`: the file
// has y up, as Blender writes OBJ by default, so its (x, y, z) is the body's (x, -z, y); otherwise it is used as it
// is), scaled by `scale` along the body's axes and moved by `offset`, then placed with the body's orientation and
// position.
//
// A flat POD holding only the registry handle (no heap), so it is memcpy-safe like the sprite. With mesh_id ==
// INVALID_MESH_ID the body keeps drawing its own shape, so a mesh can be attached first and given a file later.
typedef struct MeshComponent
{
    MeshId mesh_id;    // INVALID_MESH_ID: the body draws its own shape
    Vector3d scale;    // Per body axis, each > 0
    Vector3d offset;   // Body-local, after scaling
    ColourRgba tint;   // Multiplies each part's colour and texture; white = as the file has it
    bool y_up;         // The file has y up (see above)
} MeshComponent;

// Settings of a new mesh component. The path is stored inline (not borrowed), as a sprite's texture path.
typedef struct MeshComponentParams
{
    char path[MESH_REGISTRY_PATH_MAX]; // "" = no mesh yet
    Vector3d scale;
    Vector3d offset;
    ColourRgba tint;
    bool y_up;
} MeshComponentParams;

// The settings a new mesh component starts with: no file, unit scale, no offset, untinted, y up.
MeshComponentParams MeshComponent_DefaultParams(void);

// Build a mesh component from params. An empty path gives one with no mesh; a non-empty path is loaded through
// MeshRegistry_LoadOrGet. False for NULL arguments, a scale that is not positive and finite, an offset that is not
// finite, or a mesh that fails to load.
bool MeshComponent_Initialise(MeshComponent *component, const MeshComponentParams *params);

// Whether the component's numbers are ones MeshComponent_Initialise accepts (the mesh itself is optional).
bool MeshComponent_IsValid(const MeshComponent *component);

// Whether the component has a loaded mesh, i.e. the body draws it in place of its shape.
bool MeshComponent_HasMesh(const MeshComponent *component);

// The params that make `component` again (its mesh's path from the registry, "" for none).
MeshComponentParams MeshComponent_ParamsOf(const MeshComponent *component);

// A point or direction of the mesh, in the file's axes, turned into the body's axes (the y-up swap when `y_up`).
Vector3d MeshComponent_FileToBody(const MeshComponent *component, Vector3d file_vector);

#endif // MESH_COMPONENT_H
