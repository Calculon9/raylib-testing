#ifndef GEOMETRY_EDITOR_H
#define GEOMETRY_EDITOR_H

#include "input/pointer_input.h"
#include "world/world.h"

InputRouteResult UpdateGeometryEditor(World2d *world, const InputFrame *input);
void GeometryEditor_DrawHandles(const World2d *world, Camera2d *universe_camera);

// The colour the geometry editor draws the selected solid's wireframe in (separate from the entity's own line colour).
#define GEOMETRY_EDITOR_WIREFRAME_COLOUR ((ColourRgba){0, 228, 255, 255})

// True when the geometry editor is on and entity is the selected object: its full mesh is then drawn as a wireframe.
bool GeometryEditor_ShowsWireframe(const Newtonoid2d *entity);

// Give `object` (in `world`) the outline `vertices` (its own unturned axes, from its anchor; `count` must match its
// vertex count), then rebuild its cached geometry (bounds, centre, inertia; its mass is kept), move it in the world's
// space map and stop its motion: the vertex drag's path, for whole-outline edits such as the transform tool's scale.
// False (nothing changed) when the count differs or an argument is missing.
bool GeometryEditor_ReshapeEntity(World2d *world, Newtonoid2d *object, const Vector2d *vertices, size_t count);

// The footprint corner handles of the selected 3D body (a box or a hull) while the geometry editor is on: one at each
// footprint corner on its bottom and top faces, projected onto the window. Drawn in both views, after the bodies.
void GeometryEditor_DrawBodyHandles(void);

#endif