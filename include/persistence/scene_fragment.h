/**********************************************************************************************
*
SCENE FRAGMENT
*
Copy and paste of a selection of bodies (2D entities and 3D bodies) through the system clipboard. A fragment is JSON text
built from the scene codecs' own records, so a copy keeps everything a save keeps (shape, collider pieces, flags,
components, matter cells):
  {"fragment":1,"anchor":[x,y],"entities":[<2D entity records>],"bodies":[<3D body records>]}
Saved ids ("sid") in a fragment run from 1 across both lists. A reference to another copied body (a parent, a projectile's
owner) is remapped to the new body on paste; a reference to anything outside the copied set is written as 0 (none), so a
paste never points at the original's neighbours. "anchor" is the mean position of the copied bodies, and a paste moves the
anchor to the chosen point.
*
A pasted body is a new body: it gets a new id, starts awake and at rest, and is placed by the same codecs a scene load uses.
*
**********************************************************************************************/
#ifndef SCENE_FRAGMENT_H
#define SCENE_FRAGMENT_H
#include "entities/entity_id.h"
#include "math/cvectors2d.h"
#include "world/world.h"
// Put the bodies named by `ids` (2D entities and 3D bodies from any world; anything else is ignored) on the system clipboard
// as a fragment. A world's camera marker is not copied (a world has exactly one). Returns the bodies copied, 0 when none
// could be (the clipboard is then left as it was).
int SceneFragment_CopyToClipboard(const EntityId *ids, int count);
// Create the clipboard's fragment in `world`, its anchor moved to `anchor` (the world's local x and y; for a 3D world a
// body keeps its height). Only bodies of the world's own kind are made: 2D entities in a 2D world, 3D bodies in a 3D world.
// The ids of the new bodies are written to `out_ids` (at most `capacity`; NULL to skip). Returns how many bodies were made,
// 0 when the clipboard holds no fragment or nothing in it fits the world. Run it at the command drain, not mid-update.
int SceneFragment_PasteFromClipboard(World *world, Vector2d anchor, EntityId *out_ids, int capacity);
#endif
