/**********************************************************************************************
*
MESH FIELDS MODULE
*
The fields of the COMP MESH card (state_manager.xml, card "comp_sec_mesh"): the selected 3D body's MeshComponent,
bound by name ("sm.mesh.<field>") as query sources and write callbacks in the same way as the 3D Body card
(body3d_fields.h). An edit is applied to the component at once; a new path loads the file through the mesh registry
and is refused (the field reverts) when it cannot be loaded; so is a clip name the mesh does not have. The Y UP and PLAY
chips and the FIT button are wired by the panel (MeshFields_QueryYUp / ToggleYUp, MeshFields_QueryPlaying /
TogglePlaying, MeshFields_FitBody).
*
**********************************************************************************************/
#ifndef MESH_FIELDS_H
#define MESH_FIELDS_H

#include <stdbool.h>
#include "system/ui/ui_loader.h" // UIBinding

// Resolve a "sm.mesh.*" binding name: path, scale, offset, tint, clip, speed and clips (read-only: the mesh's clip names).
// Any other name is UI_BIND_SRC_NONE.
UIBinding MeshFields_ResolveBinding(const char *binding_string);

// 1 while the selected body's mesh is y-up, else 0 (the Y UP chip's query source; `key` is unused).
int MeshFields_QueryYUp(int key);

// Flip the selected body's mesh between y-up and z-up. False without a selected body carrying a mesh.
bool MeshFields_ToggleYUp(void);

// 1 while the selected body's mesh clip is playing, else 0 (the PLAY chip's query source; `key` is unused).
int MeshFields_QueryPlaying(int key);

// Pause the selected body's playing clip, or play it (MeshComponent_Play: a finished clip that does not loop starts
// over). False without a selected body whose mesh has a clip.
bool MeshFields_TogglePlaying(void);

// Fit the selected body's collision pieces to its mesh (FIT PIECES TO MESH), replacing the pieces it had: one hull
// piece per mesh segment with triangles (one round the whole mesh when it has more segments than a body has pieces),
// each the tightest prism along one of the body's three axes round the segment's vertices as drawn at rest (seen along
// the axis, wrapped in their convex hull, thinned to BODY3D_MAX_HULL_POINTS corners, pushed through their extent; the
// least volume wins, the body's z on a tie). The body is rebuilt in place (Body3dFields_RebuildInPlace), so the pieces
// sit on the mesh where it is drawn and the mesh stays put. A pyramid comes out as its closest prism. False without a
// selected body carrying a loaded mesh, or when the pieces are refused.
bool MeshFields_FitBody(void);

#endif // MESH_FIELDS_H
