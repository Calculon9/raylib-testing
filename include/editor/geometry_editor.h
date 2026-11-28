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

#endif