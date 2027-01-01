#ifndef MESH_COMPONENT_H
#define MESH_COMPONENT_H

#include <stdbool.h>

#include "common/common.h"        // ColourRgba
#include "math/cvectors3d.h"      // Vector3d
#include "resources/mesh_registry.h" // MeshId, MESH_REGISTRY_PATH_MAX

// Mesh component: a render mesh (an OBJ file, mesh_registry.h) drawn INSTEAD OF a 3D body's own shape. Only the look
// changes: the body still collides, weighs and casts its shadows as its pieces (physics/body3d.h), so they are the
// mesh's collision stand-in (FIT PIECES TO MESH fits one per mesh segment). A BODY component (EntityComponent_AppliesTo).
//
// The mesh sits in the body's own axes: each vertex is turned from the file's axes into the engine's (`y_up`: the file
// has y up, as Blender writes OBJ by default, so its (x, y, z) is the body's (x, -z, y); otherwise it is used as it
// is), scaled by `scale` along the body's axes and moved by `offset`, then placed with the body's orientation and
// position.
//
// FORWARD: the engine's convention is that a body's forward is its +x axis (a 2D entity's, a launcher's LOCAL aim, the
// played body's facing). A mesh declares which body axis its front faces once it is in the body's axes (`MeshForward`):
// the file's front is taken to land on +y (as a y-up file's -z does), and the mesh is then turned about the body's z so
// that front faces the chosen axis. So a mesh made to face +x needs no exception anywhere (a scene without the setting
// takes the default, +x).
//
// A flat POD holding only the registry handle (no heap), so it is memcpy-safe like the sprite. With mesh_id ==
// INVALID_MESH_ID the body keeps drawing its own shape, so a mesh can be attached first and given a file later.
//
// ANIMATION: a mesh with clips (its .anim.json, mesh_registry.h) poses its segments by the clip `clip` at `time`
// seconds. While `playing`, MeshComponent_Advance moves the time on by `speed` times the world's time (its world must
// be running, as a launcher's cooldown), wrapping round a looping clip and stopping at either end of one that does
// not loop. With no clip (-1) the mesh is drawn at rest.
//
// COLLISION: a piece of the body linked to a segment (Body3dPiece.follows_segment, set by FIT PIECES TO MESH) moves and
// turns with that segment each frame (MeshComponent_PlacePiece, applied by the mesh animation system), so a lifted roof
// collides where it is drawn. The body's mass properties stay those of its rest pose.
// The body axis a mesh's front faces (see FORWARD above). The default for a new mesh is +x, the engine's forward.
typedef enum MeshForward
{
    MESH_FORWARD_POS_X = 0,
    MESH_FORWARD_POS_Y,
    MESH_FORWARD_NEG_X,
    MESH_FORWARD_NEG_Y,
    MESH_FORWARD_COUNT
} MeshForward;
typedef struct MeshComponent
{
    MeshId mesh_id;    // INVALID_MESH_ID: the body draws its own shape
    Vector3d scale;    // Per body axis, each > 0
    Vector3d offset;   // Body-local, after scaling
    ColourRgba tint;   // Multiplies each part's colour and texture; white = as the file has it
    int clip;          // Index of the clip in the mesh, or -1 for the rest pose
    float time;        // Seconds into the clip
    float speed;       // Play rate (1 = as authored; negative plays backwards)
    bool y_up;         // The file has y up (see above)
    MeshForward forward; // The body axis the mesh's front faces
    bool playing;      // The time moves on with the world
} MeshComponent;

// Settings of a new mesh component. The path is stored inline (not borrowed), as a sprite's texture path.
typedef struct MeshComponentParams
{
    char path[MESH_REGISTRY_PATH_MAX]; // "" = no mesh yet
    Vector3d scale;
    Vector3d offset;
    ColourRgba tint;
    bool y_up;
    MeshForward forward;
    char clip[MESH_NAME_MAX]; // Clip name ("" = rest pose)
    float time;
    float speed;
    bool playing;
} MeshComponentParams;

// The settings a new mesh component starts with: no file, unit scale, no offset, untinted, y up, facing +x, no clip, speed 1.
MeshComponentParams MeshComponent_DefaultParams(void);

// Build a mesh component from params. An empty path gives one with no mesh; a non-empty path is loaded through
// MeshRegistry_LoadOrGet. The clip is looked up by name in the mesh (an unknown name, or one without a mesh, is no
// clip, with a warning) and the time is brought into its length. False for NULL arguments, a scale that is not
// positive and finite, an offset, time or speed that is not finite, or a mesh that fails to load.
bool MeshComponent_Initialise(MeshComponent *component, const MeshComponentParams *params);

// Whether the component's numbers are ones MeshComponent_Initialise accepts (the mesh itself is optional).
bool MeshComponent_IsValid(const MeshComponent *component);

// Whether the component has a loaded mesh, i.e. the body draws it in place of its shape.
bool MeshComponent_HasMesh(const MeshComponent *component);

// The params that make `component` again (its mesh's path from the registry, "" for none).
MeshComponentParams MeshComponent_ParamsOf(const MeshComponent *component);

// A forward axis's name ("+x", "+y", "-x", "-y") and its parse (case-insensitive; false for any other text), for the
// COMP card and the scene file.
const char *MeshForward_Name(MeshForward forward);
bool MeshForward_Parse(const char *text, MeshForward *out);
// A point or direction of the mesh, in the file's axes, turned into the body's axes: the y-up swap when `y_up`, then the
// quarter turn about z that brings the mesh's front to `forward`.
Vector3d MeshComponent_FileToBody(const MeshComponent *component, Vector3d file_vector);

// Where a collision piece that follows a segment goes when the segment is posed by `pose` (RenderMesh_Pose): the piece
// is at rest at `rest_offset` turned by `rest_orientation` (the body's axes, from its centre of mass, as the mesh's offset
// is), and moves and turns with the segment's mesh points as the mesh is drawn. Its centre lands exactly where the mesh
// point under it goes; its turn is the segment's, seen in the body's axes, which is exact for an even scale (with an
// uneven one the mesh is stretched, which a rigid piece cannot follow).
void MeshComponent_PlacePiece(const MeshComponent *component, const MeshSegmentPose *pose, Vector3d rest_offset,
                              Quaternion3d rest_orientation, Vector3d *out_offset, Quaternion3d *out_orientation);

// Move a playing clip on by `dt` seconds of world time times its speed: round a looping clip, or to either end of one
// that does not loop, where it stops playing. Nothing without a clip or while it is not playing.
void MeshComponent_Advance(MeshComponent *component, float dt);

// Start the clip playing; one that does not loop and has reached its end (by its speed's direction) starts over.
void MeshComponent_Play(MeshComponent *component);

#endif // MESH_COMPONENT_H
