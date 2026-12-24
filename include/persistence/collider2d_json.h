/**********************************************************************************************
*
COLLIDER2D JSON
*
The "pieces" list of a 2D entity's collider as saved in scenes and prefabs (mirrors the 3D body's "pieces"):
  "pieces":[{"shape":"box"|"circle"|"polygon","half":[x,y],"offset":[x,y],"rot":radians,"points":[[x,y],...]},...]
"half" is a box's half-extents or a circle's radius (both numbers equal); "points" is a polygon piece's convex,
counter-clockwise corners about its own centre. The list is written ONLY for a custom collider (Collider2d.custom);
without it a reader fits the pieces from the outline, so old files and unedited entities are unchanged.
*
**********************************************************************************************/
#ifndef COLLIDER2D_JSON_H
#define COLLIDER2D_JSON_H
#include <stdbool.h>
#include "cJSON.h"
#include "persistence/scene_internal.h"
#include "physics/collider2d.h"
// Write `,"pieces":[...]` (with its leading comma) to a scene. Writes nothing unless the collider is custom.
void Collider2dJson_WriteScene(SceneWriteCtx *ctx, const Collider2d *collider);
// Add a "pieces" array to `object` (a prefab shape). Adds nothing unless the collider is custom. Numbers are rounded
// to the shortest text that still reads back as the same float, so a prefab round-trips exactly.
void Collider2dJson_AddToObject(cJSON *object, const Collider2d *collider);
// Read a "pieces" array into a custom collider, validating the shape names, counts, finite values and that every
// polygon is convex and fits the pool. No live state is touched. False (out untouched) when the list is malformed.
bool Collider2dJson_Parse(const cJSON *pieces, Collider2d *out);
#endif
