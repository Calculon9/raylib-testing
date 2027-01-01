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
one run of triangles per material (`usemtl`) and segment (`o` / `g`), each with its texture (or none) and its diffuse
colour. Faces with more than three corners are split into a fan of triangles; a face without normals gets its flat
normal; a face without texture coordinates gets (0, 0). Texture coordinates are flipped in v (OBJ puts v = 0 at the
bottom of the image, the texture registry's images start at the top).
*
Supported OBJ lines: v, vt, vn, f (v, v/t, v//n and v/t/n, negative indices relative to the end), usemtl, mtllib, o, g.
Any other line (s, comments) is ignored. Supported MTL lines: newmtl, Kd, d, map_Kd. Paths in mtllib and map_Kd are
relative to the file that names them.
*
SEGMENTS AND CLIPS (rigid segmented animation). Each OBJ object or group (`o name` / `g name`; the faces before any are
the unnamed segment 0) is a SEGMENT: a rigid piece that an animation turns and moves as a whole, as PS1-era models were
animated. The rig and its clips are in an optional JSON file beside the OBJ, its name with ".obj" replaced by
".anim.json" (house.obj -> house.anim.json); without one the mesh has its segments and no clips.
*
  {"segments": {"<name>": {"pivot": [x, y, z], "parent": "<name>"}, ...},
   "clips": [{"name": "<name>", "length": <seconds>, "loop": true,
              "tracks": {"<segment>": [{"t": <seconds>, "turn": [x, y, z], "move": [x, y, z]}, ...], ...}}, ...]}
*
A segment turns about its PIVOT (file axes and units; default the centre of its own vertices' box) and follows its
PARENT (default none), so an arm can hang from a torso. A track's keys are in time order; between two keys the turns
(degrees about x, then y, then z, in the file's axes, as the Body card's Turn field) and moves (file units) are blended
in a straight line, so a key of 360 after one of 0 spins a full turn. Before the first key and after the last the
nearest key holds; a segment with no track in a clip stays at rest. Unknown segment names are warned about and skipped.
*
OWNERSHIP (per OWNERSHIP.md): the registry is the SOLE owner of every mesh's arrays (vertices, parts, segments, clips,
tracks and keys). All of them are freed in MeshRegistry_Shutdown, and nowhere else. MeshRegistry_Get hands out
borrowed pointers into them, valid until shutdown (the arrays never move once loaded).
*
**********************************************************************************************/
#ifndef MESH_REGISTRY_H
#define MESH_REGISTRY_H

#include <stdbool.h>
#include <stdint.h>

#include "common/common.h"           // ColourRgba
#include "math/cvectors3d.h"         // Vector3d, Quaternion3d
#include "resources/texture_registry.h" // TextureId, TEXTURE_REGISTRY_PATH_MAX

// Opaque handle into the mesh registry: a dense 1-based index, as TextureId (meshes are never released mid-session).
typedef uint32_t MeshId;

// Reserved "no mesh" sentinel, zero so a zeroed field means "unset".
#define INVALID_MESH_ID ((MeshId)0)

// Longest mesh path the registry stores inline (the same budget as a texture path).
#define MESH_REGISTRY_PATH_MAX TEXTURE_REGISTRY_PATH_MAX

// Most segments one mesh may have (faces of further objects or groups join the last one, with a warning).
#define MESH_MAX_SEGMENTS 32

// Longest segment or clip name kept, with its terminator (longer names are cut).
#define MESH_NAME_MAX 32

// One corner of a triangle, in the file's own axes and units.
typedef struct MeshVertex
{
    Vector3d position;
    Vector3d normal; // Unit length
    Vector2d uv;     // Texture coordinate (v already flipped to the image's top-down rows)
} MeshVertex;

// A run of triangles drawn with one material, all of one segment.
typedef struct MeshPart
{
    int first_vertex;  // Index of the part's first vertex in RenderMesh.vertices
    int vertex_count;  // A multiple of three
    int segment;       // Index into RenderMesh.segments
    TextureId texture; // Its material's map_Kd, or INVALID_TEXTURE_ID
    ColourRgba colour; // Its material's Kd and d (white when the part has no material)
} MeshPart;

// A rigid piece of the mesh (an OBJ object or group).
typedef struct MeshSegment
{
    char name[MESH_NAME_MAX]; // "" for the faces before any `o` / `g`
    Vector3d pivot;           // What it turns about (file axes)
    int parent;               // Index of the segment it follows, or -1
} MeshSegment;

// One key of a track: where its segment is at `time`.
typedef struct MeshKey
{
    float time;    // Seconds from the clip's start
    Vector3d turn; // Radians about x, then y, then z (file axes), as Quaternion_FromTurns takes them
    Vector3d move; // File units
} MeshKey;

// One segment's keys in a clip.
typedef struct MeshTrack
{
    int segment;   // Index into RenderMesh.segments
    int first_key; // Index of its first key in RenderMesh.keys
    int key_count; // At least one
} MeshTrack;

// A named animation.
typedef struct MeshClip
{
    char name[MESH_NAME_MAX];
    float length;    // Seconds (> 0)
    bool loop;       // Wraps round at its end, else holds its last pose
    int first_track; // Index of its first track in RenderMesh.tracks
    int track_count;
} MeshClip;

// A loaded mesh. Every pointer is borrowed from the registry (see OWNERSHIP above).
typedef struct RenderMesh
{
    const MeshVertex *vertices;
    int vertex_count;
    const MeshPart *parts;
    int part_count;
    const MeshSegment *segments; // At least one
    int segment_count;
    const MeshClip *clips;
    int clip_count;
    const MeshTrack *tracks;
    const MeshKey *keys;
    Vector3d bounds_min; // The smallest box round every vertex at rest, in the file's axes
    Vector3d bounds_max;
} RenderMesh;

// Where a segment is in one pose: a point p of it (file axes, at rest) goes to rotation * p + translation.
typedef struct MeshSegmentPose
{
    Quaternion3d rotation;
    Vector3d translation;
} MeshSegmentPose;

// Load-once accessor: the existing id when `path` is already loaded, otherwise the OBJ (with its MTL and its
// .anim.json) is read, stored and given a new id. INVALID_MESH_ID (with LOG_ERROR) for a NULL or empty path, a file
// that cannot be read, or one with no triangles. A path that failed is tried again on the next call (nothing is stored
// for it). A rig file that is malformed is warned about and the mesh loads without clips.
MeshId MeshRegistry_LoadOrGet(const char *path);

// The mesh `id` names, into *out. False (and *out untouched) for INVALID_MESH_ID or an unknown id.
bool MeshRegistry_Get(MeshId id, RenderMesh *out);

// The load path recorded for `id`, or NULL for INVALID_MESH_ID or an unknown id. Borrowed: valid until the registry
// grows or shuts down, so copy it if it must be kept.
const char *MeshRegistry_GetPath(MeshId id);

// The index of the clip named `name` in `mesh`, or -1 when it has none of that name.
int RenderMesh_FindClip(const RenderMesh *mesh, const char *name);

// The pose of every segment of `mesh` at `time` seconds into clip `clip` (an index, or -1 for the rest pose) into
// out_poses[0 .. segment_count), each with its parents' poses applied. `time` is taken as it is (the caller wraps or
// clamps it to the clip's length).
void RenderMesh_Pose(const RenderMesh *mesh, int clip, float time, MeshSegmentPose out_poses[MESH_MAX_SEGMENTS]);

// Free every mesh and the registry's own storage. Idempotent; the only place mesh memory is released.
void MeshRegistry_Shutdown(void);

#endif // MESH_REGISTRY_H
