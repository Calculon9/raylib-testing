/**********************************************************************************************
*
COLLIDER2D JSON
*
Reads and writes the optional "pieces" list of a 2D entity (see persistence/collider2d_json.h).
*
**********************************************************************************************/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "persistence/collider2d_json.h"
#include "persistence/scene_json.h"
// The saved name of each piece shape (Piece2dShape order).
static const char *const s_shape_names[PIECE2D_SHAPE_COUNT] = {"box", "circle", "polygon"};
// The index of the shape named `name`, or -1.
static int ShapeIndexOf(const char *name)
{
    for (int i = 0; name && i < PIECE2D_SHAPE_COUNT; i++)
    {
        if (strcmp(name, s_shape_names[i]) == 0)
        {
            return i;
        }
    }
    return -1;
}
// The "half" a piece is saved with: a circle writes its radius once (in both slots), a box its two half-extents. A
// polygon's half is derived from its points, so it is not saved.
static bool SavesHalf(const Piece2d *piece)
{
    return piece->shape != PIECE2D_POLYGON;
}
//----------------------------------------------------------------------------------
// Writing
//----------------------------------------------------------------------------------
// Write `,"pieces":[...]` to a scene (only for a custom collider).
void Collider2dJson_WriteScene(SceneWriteCtx *ctx, const Collider2d *collider)
{
    if (!collider || !collider->custom || collider->piece_count < 1)
    {
        return;
    }
    SceneWrite_Printf(ctx, ",\"pieces\":[");
    for (int k = 0; k < collider->piece_count; k++)
    {
        const Piece2d *piece = &collider->pieces[k];
        SceneWrite_Printf(ctx, "%s{\"shape\":\"%s\"", k > 0 ? "," : "", s_shape_names[piece->shape]);
        if (SavesHalf(piece))
        {
            SceneWrite_Printf(ctx, ",\"half\":");
            SceneWrite_Vec2(ctx, piece->half_extents);
        }
        SceneWrite_Printf(ctx, ",\"offset\":");
        SceneWrite_Vec2(ctx, piece->offset);
        SceneWrite_Printf(ctx, ",\"rot\":");
        SceneWrite_Float(ctx, piece->angle);
        if (piece->shape == PIECE2D_POLYGON)
        {
            SceneWrite_Printf(ctx, ",\"points\":[");
            for (int i = 0; i < piece->count; i++)
            {
                SceneWrite_Printf(ctx, i > 0 ? "," : "");
                SceneWrite_Vec2(ctx, collider->points[piece->first + i]);
            }
            SceneWrite_Printf(ctx, "]");
        }
        SceneWrite_Printf(ctx, "}");
    }
    SceneWrite_Printf(ctx, "]");
}
// A float as a JSON number in its shortest exact text. Formatting with 9 significant digits and reading that back
// gives the double nearest the decimal, which cJSON prints as the same short text and which narrows to the same float.
static cJSON *ExactNumber(float value)
{
    char text[32];
    snprintf(text, sizeof text, "%.9g", (double)(isfinite(value) ? value : 0.0f));
    return cJSON_CreateNumber(strtod(text, NULL));
}
// A two-number JSON array.
static cJSON *Vec2Array(Vector2d value)
{
    cJSON *array = cJSON_CreateArray();
    cJSON_AddItemToArray(array, ExactNumber(value.x));
    cJSON_AddItemToArray(array, ExactNumber(value.y));
    return array;
}
// Add a "pieces" array to a prefab shape object (only for a custom collider).
void Collider2dJson_AddToObject(cJSON *object, const Collider2d *collider)
{
    if (!object || !collider || !collider->custom || collider->piece_count < 1)
    {
        return;
    }
    cJSON *list = cJSON_AddArrayToObject(object, "pieces");
    for (int k = 0; k < collider->piece_count; k++)
    {
        const Piece2d *piece = &collider->pieces[k];
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "shape", s_shape_names[piece->shape]);
        if (SavesHalf(piece))
        {
            cJSON_AddItemToObject(item, "half", Vec2Array(piece->half_extents));
        }
        cJSON_AddItemToObject(item, "offset", Vec2Array(piece->offset));
        cJSON_AddItemToObject(item, "rot", ExactNumber(piece->angle));
        if (piece->shape == PIECE2D_POLYGON)
        {
            cJSON *points = cJSON_AddArrayToObject(item, "points");
            for (int i = 0; i < piece->count; i++)
            {
                cJSON_AddItemToArray(points, Vec2Array(collider->points[piece->first + i]));
            }
        }
        cJSON_AddItemToArray(list, item);
    }
}
//----------------------------------------------------------------------------------
// Reading
//----------------------------------------------------------------------------------
// Parse one piece object. Its polygon corners are appended to `points` (which holds `*point_count` so far).
static bool ParsePiece(const cJSON *json, Piece2d *out, Vector2d *points, int *point_count)
{
    *out = (Piece2d){0};
    const int shape = cJSON_IsObject(json) ? ShapeIndexOf(SceneJson_String(json, "shape")) : -1;
    if (shape < 0 || !SceneJson_Vec2(json, "offset", &out->offset, ZERO_VECTOR_2D) ||
        !SceneJson_Float(json, "rot", &out->angle, 0.0f))
    {
        return false;
    }
    out->shape = (Piece2dShape)shape;
    if (out->shape != PIECE2D_POLYGON)
    {
        // A box or circle needs its size; a circle's radius is its x (y is made equal).
        if (!SceneJson_Item(json, "half") || !SceneJson_Vec2(json, "half", &out->half_extents, ZERO_VECTOR_2D))
        {
            return false;
        }
        if (out->shape == PIECE2D_CIRCLE)
        {
            out->half_extents.y = out->half_extents.x;
        }
        return true;
    }
    // A polygon: 3 .. COLLIDER2D_MAX_PIECE_POINTS corners, taken from the shared pool.
    const cJSON *corners = SceneJson_Item(json, "points");
    const int count = cJSON_IsArray(corners) ? cJSON_GetArraySize(corners) : 0;
    if (count < 3 || count > COLLIDER2D_MAX_PIECE_POINTS || *point_count + count > COLLIDER2D_MAX_POINTS)
    {
        return false;
    }
    out->first = *point_count;
    out->count = count;
    for (int i = 0; i < count; i++)
    {
        if (!SceneJson_ReadVec2(cJSON_GetArrayItem(corners, i), &points[*point_count + i]))
        {
            return false;
        }
    }
    *point_count += count;
    return true;
}
// Read a "pieces" array into a custom collider.
bool Collider2dJson_Parse(const cJSON *pieces, Collider2d *out)
{
    const int piece_count = cJSON_IsArray(pieces) ? cJSON_GetArraySize(pieces) : 0;
    if (!out || piece_count < 1 || piece_count > MAX_COLLIDER_PIECES)
    {
        return false;
    }
    Piece2d list[MAX_COLLIDER_PIECES];
    Vector2d points[COLLIDER2D_MAX_POINTS];
    int point_count = 0;
    for (int k = 0; k < piece_count; k++)
    {
        if (!ParsePiece(cJSON_GetArrayItem(pieces, k), &list[k], points, &point_count))
        {
            return false;
        }
    }
    // SetPieces checks the sizes and that every polygon is convex and counter-clockwise, then builds the caches.
    Collider2d result = {0};
    if (!Collider2d_SetPieces(&result, list, piece_count, points, point_count))
    {
        return false;
    }
    *out = result;
    return true;
}
