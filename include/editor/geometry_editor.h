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

// Give `object` (in `world`) the outline `vertices` (its own unturned axes, from its anchor; `count` of them, 3 ..
// MAX_SHAPE_VERTICES, so a vertex can be added or removed), then rebuild its cached geometry (bounds, centre, inertia;
// its mass is kept), move it in the world's space map and stop its motion: the vertex drag's path, for whole-outline
// edits such as the transform tool's scale. False (nothing changed) for a count out of range or a missing argument.
//
// ADDING AND REMOVING VERTICES (while the geometry editor is on, for a 2D entity's outline and for a selected 3D
// body's chosen piece): a double-click on an edge adds a vertex there and grabs it, so it can be dragged out at once
// (a 2D outline or a box / hull piece's prism outline: on the edge; a convex piece: anywhere on its surface, the new
// corner pulled just outside that face). Delete with the pointer over a handle removes that vertex (an outline keeps
// at least three, a convex solid four); Delete elsewhere deletes the selection as usual. Each is one undo step.
bool GeometryEditor_ReshapeEntity(World2d *world, Newtonoid2d *object, const Vector2d *vertices, size_t count);

// GeometryEditor_ReshapeEntity's core, which keeps the entity's motion (for reshapes the simulation makes, such as a
// matter entity breaking): the outline `vertices` (from the new `anchor`) and, when `collider` is not NULL, those
// collider pieces (a custom collider is kept by the rebuild), placed with the anchor moved to `anchor`, then the cached
// geometry rebuilt and the entity moved in the world's space map (off the cells it covered before). False (nothing
// changed) as GeometryEditor_ReshapeEntity.
bool GeometryEditor_ReshapeEntityAt(World2d *world, Newtonoid2d *object, Vector2d anchor, const Collider2d *collider,
                                    const Vector2d *vertices, size_t count);

// The footprint corner handles of the selected 3D body (a box or a hull) while the geometry editor is on: one at each
// footprint corner on its bottom and top faces, projected onto the window. Drawn in both views, after the bodies.
void GeometryEditor_DrawBodyHandles(void);

#endif