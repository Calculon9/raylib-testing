/**********************************************************************************************
*
MESH FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/mesh_fields.h"

#include <math.h>   // fminf, fmaxf
#include <stdio.h>  // snprintf
#include <string.h> // strcmp

#include "colour/colour.h"             // Colour_ParseText / Colour_FormatText
#include "entities/entity_registry.h"  // EntityRegistry_GetMesh
#include "system/ui/body3d_fields.h"   // Body3dFields_SelectedBody, Body3dFields_RebuildInPlace
#include <stdlib.h>                    // qsort (the fit's convex hull)
#include "memory/cmemory.h"          // AllocateBytes / Deallocate (the fit's working lists)

// The fields of the card, as binding keys.
typedef enum MeshField
{
    MESH_FIELD_PATH = 0, // The OBJ file ("" = none: the body draws its shape)
    MESH_FIELD_SCALE,    // Per body axis
    MESH_FIELD_OFFSET,   // Body-local
    MESH_FIELD_TINT,     // As text ("#RRGGBB" or a name, Colour_ParseText)
    MESH_FIELD_CLIP,     // The playing clip's name ("" = rest pose)
    MESH_FIELD_SPEED,    // The clip's play rate
    MESH_FIELD_CLIPS,    // Read-only: the names of the mesh's clips, so the Clip field can be filled in
    MESH_FIELD_FORWARD   // The body axis the mesh's front faces, as text (+x, +y, -x, -y)
} MeshField;

// Text of the string fields (the query hands out a pointer into these).
static char s_path_text[MESH_REGISTRY_PATH_MAX];
static char s_tint_text[16];
static char s_clip_text[MESH_NAME_MAX];
static char s_clips_text[128];
static char s_forward_text[4];

// The selected body's mesh component, or NULL when the primary is not a body or has none.
static MeshComponent *SelectedMesh(void)
{
    const Body3d *body = Body3dFields_SelectedBody();
    return (body && body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
}

// Read one field of the selected body's mesh; BIND_NONE without one (the card is hidden then).
static BindingValue MeshFields_Query(int key)
{
    const MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    switch ((MeshField)key)
    {
    case MESH_FIELD_PATH:
    {
        const char *path = MeshRegistry_GetPath(mesh->mesh_id);
        snprintf(s_path_text, sizeof s_path_text, "%s", path ? path : "");
        return (BindingValue){.type = BIND_STRING, .as.s = s_path_text};
    }
    case MESH_FIELD_SCALE:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = mesh->scale};
    case MESH_FIELD_OFFSET:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = mesh->offset};
    case MESH_FIELD_TINT:
        Colour_FormatText(mesh->tint, s_tint_text, sizeof s_tint_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_tint_text};
    case MESH_FIELD_CLIP:
        snprintf(s_clip_text, sizeof s_clip_text, "%s", MeshComponent_ParamsOf(mesh).clip);
        return (BindingValue){.type = BIND_STRING, .as.s = s_clip_text};
    case MESH_FIELD_FORWARD:
        snprintf(s_forward_text, sizeof s_forward_text, "%s", MeshForward_Name(mesh->forward));
        return (BindingValue){.type = BIND_STRING, .as.s = s_forward_text};
    case MESH_FIELD_SPEED:
        return (BindingValue){.type = BIND_FLOAT, .as.f = mesh->speed};
    case MESH_FIELD_CLIPS:
    {
        // Every clip's name, comma separated ("none" without any; the line is cut when it is long).
        RenderMesh loaded;
        s_clips_text[0] = '\0';
        size_t used = 0;
        const int count = MeshRegistry_Get(mesh->mesh_id, &loaded) ? loaded.clip_count : 0;
        for (int i = 0; i < count && used < sizeof s_clips_text; i++)
        {
            int written = snprintf(s_clips_text + used, sizeof s_clips_text - used, "%s%s", i ? ", " : "",
                                   loaded.clips[i].name);
            used += (written > 0) ? (size_t)written : 0;
        }
        return (BindingValue){.type = BIND_STRING, .as.s = count ? s_clips_text : "none"};
    }
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Apply an edit to the selected body's mesh: the component is made again from its params with the field changed
// (MeshComponent_Initialise validates it and loads a new path), so a refused value leaves it as it was and the field
// reverts. False for a wrong type, a refused value or no mesh.
static bool MeshFields_Write(int key, BindingValue value)
{
    MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return false;
    }
    MeshComponentParams params = MeshComponent_ParamsOf(mesh);
    switch ((MeshField)key)
    {
    case MESH_FIELD_PATH:
        if (value.type != BIND_STRING || !value.as.s || strlen(value.as.s) >= sizeof params.path)
        {
            return false;
        }
        snprintf(params.path, sizeof params.path, "%s", value.as.s);
        break;
    case MESH_FIELD_SCALE:
    case MESH_FIELD_OFFSET:
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        *(key == MESH_FIELD_SCALE ? &params.scale : &params.offset) = value.as.v3;
        break;
    case MESH_FIELD_TINT:
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &params.tint))
        {
            return false;
        }
        break;
    case MESH_FIELD_CLIP:
    {
        // A clip the mesh has (or "" for the rest pose), from its start; an unknown name is refused.
        RenderMesh loaded;
        if (value.type != BIND_STRING || !value.as.s || strlen(value.as.s) >= sizeof params.clip ||
            (value.as.s[0] != '\0' &&
             !(MeshRegistry_Get(mesh->mesh_id, &loaded) && RenderMesh_FindClip(&loaded, value.as.s) >= 0)))
        {
            return false;
        }
        snprintf(params.clip, sizeof params.clip, "%s", value.as.s);
        params.time = 0.0f;
        params.playing = params.playing && value.as.s[0] != '\0';
        break;
    }
    case MESH_FIELD_FORWARD:
        if (value.type != BIND_STRING || !MeshForward_Parse(value.as.s, &params.forward))
        {
            return false; // Not one of +x, +y, -x, -y: the field reverts
        }
        break;
    case MESH_FIELD_SPEED:
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        params.speed = value.as.f; // Initialise refuses a value that is not finite
        break;
    default:
        return false;
    }
    MeshComponent rebuilt;
    if (!MeshComponent_Initialise(&rebuilt, &params))
    {
        return false;
    }
    *mesh = rebuilt;
    return true;
}

UIBinding MeshFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        MeshField key;
        BindingValueType type;
    } bindings[] = {
        {"sm.mesh.path", MESH_FIELD_PATH, BIND_STRING},
        {"sm.mesh.scale", MESH_FIELD_SCALE, BIND_VECTOR3D},
        {"sm.mesh.offset", MESH_FIELD_OFFSET, BIND_VECTOR3D},
        {"sm.mesh.forward", MESH_FIELD_FORWARD, BIND_STRING},
        {"sm.mesh.tint", MESH_FIELD_TINT, BIND_STRING},
        {"sm.mesh.clip", MESH_FIELD_CLIP, BIND_STRING},
        {"sm.mesh.speed", MESH_FIELD_SPEED, BIND_FLOAT},
        {"sm.mesh.clips", MESH_FIELD_CLIPS, BIND_STRING},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = MeshFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = (bindings[i].key == MESH_FIELD_CLIPS) ? NULL : MeshFields_Write, // The list is read-only
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

int MeshFields_QueryYUp(int key)
{
    (void)key;
    const MeshComponent *mesh = SelectedMesh();
    return (mesh && mesh->y_up) ? 1 : 0;
}

bool MeshFields_ToggleYUp(void)
{
    MeshComponent *mesh = SelectedMesh();
    if (!mesh)
    {
        return false;
    }
    mesh->y_up = !mesh->y_up; // Only the drawing reads it, so no rebuild is needed
    return true;
}

int MeshFields_QueryPlaying(int key)
{
    (void)key;
    const MeshComponent *mesh = SelectedMesh();
    return (mesh && mesh->playing) ? 1 : 0;
}

bool MeshFields_TogglePlaying(void)
{
    MeshComponent *mesh = SelectedMesh();
    if (!mesh || mesh->clip < 0)
    {
        return false;
    }
    if (mesh->playing)
    {
        mesh->playing = false;
    }
    else
    {
        MeshComponent_Play(mesh);
    }
    return true;
}

// The mesh vertex `v` (file axes, at rest) as drawn on the body: turned to the body's axes, scaled and offset, so in the
// body's own frame from its centre of mass.
static Vector3d MeshPointInBody(const MeshComponent *mesh, Vector3d v)
{
    Vector3d p = MeshComponent_FileToBody(mesh, v);
    return (Vector3d){(p.x * mesh->scale.x) + mesh->offset.x, (p.y * mesh->scale.y) + mesh->offset.y,
                      (p.z * mesh->scale.z) + mesh->offset.z};
}

// The area of a counter-clockwise polygon (the shoelace sum).
static float PolygonArea(const Vector2d *points, int count)
{
    float twice = 0.0f;
    for (int i = 0; i < count; i++)
    {
        const Vector2d a = points[i];
        const Vector2d b = points[(i + 1) % count];
        twice += (a.x * b.y) - (b.x * a.y);
    }
    return 0.5f * twice;
}

// Order points by x, then y (qsort).
static int ComparePoints(const void *a, const void *b)
{
    const Vector2d *p = (const Vector2d *)a;
    const Vector2d *q = (const Vector2d *)b;
    return (p->x < q->x) ? -1 : (p->x > q->x) ? 1 : (p->y < q->y) ? -1 : (p->y > q->y) ? 1 : 0;
}

// The convex hull of `count` points (any number; `points` is sorted in place) into `out` (room for 2 * count + 1),
// counter-clockwise with no collinear corners, by the monotone chain: the lower hull left to right, then the upper
// right to left, each time dropping the last corner while it does not turn left. Returns the corner count.
static int HullOfPoints(Vector2d *points, int count, Vector2d *out)
{
    qsort(points, (size_t)count, sizeof *points, ComparePoints);
    int k = 0;
    for (int i = 0; i < count; i++) // Lower hull
    {
        while (k >= 2 && ((out[k - 1].x - out[k - 2].x) * (points[i].y - out[k - 2].y)) -
                                 ((out[k - 1].y - out[k - 2].y) * (points[i].x - out[k - 2].x)) <= 1e-12f)
        {
            k--;
        }
        out[k++] = points[i];
    }
    for (int i = count - 2, lower = k + 1; i >= 0; i--) // Upper hull
    {
        while (k >= lower && ((out[k - 1].x - out[k - 2].x) * (points[i].y - out[k - 2].y)) -
                                     ((out[k - 1].y - out[k - 2].y) * (points[i].x - out[k - 2].x)) <= 1e-12f)
        {
            k--;
        }
        out[k++] = points[i];
    }
    return (k > 1) ? k - 1 : k; // The last corner repeats the first
}
// Thin a convex polygon to at most `budget` corners by dropping, one at a time, the corner whose triangle with its two
// neighbours is smallest (it changes the outline least). The result stays convex, inside the original. Returns the
// new count.
static int ThinPolygon(Vector2d *points, int count, int budget)
{
    while (count > budget)
    {
        int smallest = 0;
        float smallest_area = INFINITY;
        for (int i = 0; i < count; i++)
        {
            const Vector2d a = points[(i + count - 1) % count];
            const Vector2d b = points[i];
            const Vector2d c = points[(i + 1) % count];
            const float area = fabsf(((b.x - a.x) * (c.y - a.y)) - ((b.y - a.y) * (c.x - a.x)));
            if (area < smallest_area)
            {
                smallest_area = area;
                smallest = i;
            }
        }
        for (int i = smallest; i + 1 < count; i++)
        {
            points[i] = points[i + 1];
        }
        count--;
    }
    return count;
}

// Fit one hull piece round `count` points (the body's frame): for each of the body's three axes, the points seen along
// it are wrapped in their 2D convex hull (thinned to BODY3D_MAX_HULL_POINTS corners) and pushed through their extent
// along it, and the prism with the least volume is kept. Its own z lies along that axis (a turn of 0, 120 or 240
// degrees about (1, 1, 1), which carries x to y to z: its own x, y are then the other two axes in turn). `scratch`
// holds 3 * count + 1 points. False when the points have no area along any axis.
static bool FitPrismPiece(const Vector3d *points, int count, Vector2d *scratch, Body3dPiece *out)
{
    float best_volume = INFINITY;
    // The body's z is tried first, so a tie (a box) keeps the piece upright in the body's own axes.
    for (int step = 0; step < 3; step++)
    {
        const int axis = (step + 2) % 3;
        // The piece's own x, y and z as body axes: z along `axis`, x and y the next two in turn (z, x, y).
        const int ax = (axis + 1) % 3;
        const int ay = (axis + 2) % 3;
        Vector2d *flat = scratch;
        Vector2d *hull = scratch + count;
        float low = INFINITY, high = -INFINITY;
        for (int i = 0; i < count; i++)
        {
            const float c[3] = {points[i].x, points[i].y, points[i].z};
            flat[i] = (Vector2d){c[ax], c[ay]};
            low = fminf(low, c[axis]);
            high = fmaxf(high, c[axis]);
        }
        int corners = HullOfPoints(flat, count, hull);
        if (corners < 3)
        {
            continue;
        }
        corners = ThinPolygon(hull, corners, BODY3D_MAX_HULL_POINTS);
        const float volume = PolygonArea(hull, corners) * (high - low);
        if (!(volume > 1e-9f) || volume >= best_volume)
        {
            continue;
        }
        best_volume = volume;
        // The footprint as it lies (Body3d_Make centres it on its centroid and moves the offset to match); the offset
        // is the middle of the extent along the piece's own z.
        Body3dPiece piece = {.shape = BODY3D_SHAPE_HULL, .half_extents = {0.0f, 0.0f, 0.5f * (high - low)},
                             .hull_count = corners};
        for (int i = 0; i < corners; i++)
        {
            piece.hull_points[i] = hull[i];
        }
        const float middle = 0.5f * (low + high);
        piece.offset = (Vector3d){axis == 0 ? middle : 0.0f, axis == 1 ? middle : 0.0f, axis == 2 ? middle : 0.0f};
        const Vector3d diagonal = VectorNormalize_3d((Vector3d){1.0f, 1.0f, 1.0f});
        piece.orientation = (axis == 2) ? IDENTITY_QUATERNION
                                        : Quaternion_FromAxisAngle(diagonal, (axis == 0 ? 2.0f : 4.0f) * PI / 3.0f);
        *out = piece;
    }
    return best_volume < INFINITY;
}

// Fit one convex piece round `count` points (the body's frame): its corners are the points furthest out in 26 spread
// directions (the 6 axes, then the 8 corner diagonals, then the 12 directions between pairs of axes), each kept once,
// at most BODY3D_MAX_CONVEX_POINTS of them. That holds every corner of a box, a wedge or a pyramid exactly (and the
// extremes of a rounder shape, inside it). The piece is centred on the points' box (Body3d_Make re-centres it on its
// centre of mass, moving the offset to match). False when the corners span no volume (a flat segment).
static bool FitConvexPiece(const Vector3d *points, int count, Body3dPiece *out)
{
    static const float s = 0.57735027f; // 1 / sqrt(3)
    static const float q = 0.70710678f; // 1 / sqrt(2)
    static const Vector3d directions[26] = {
        {1, 0, 0},  {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},  {0, 0, -1},
        {s, s, s},  {s, s, -s}, {s, -s, s}, {s, -s, -s}, {-s, s, s}, {-s, s, -s}, {-s, -s, s}, {-s, -s, -s},
        {q, q, 0},  {q, -q, 0}, {-q, q, 0}, {-q, -q, 0}, {q, 0, q}, {q, 0, -q}, {-q, 0, q}, {-q, 0, -q},
        {0, q, q},  {0, q, -q}, {0, -q, q}, {0, -q, -q}};
    Vector3d low = points[0], high = points[0];
    for (int i = 1; i < count; i++)
    {
        low = (Vector3d){fminf(low.x, points[i].x), fminf(low.y, points[i].y), fminf(low.z, points[i].z)};
        high = (Vector3d){fmaxf(high.x, points[i].x), fmaxf(high.y, points[i].y), fmaxf(high.z, points[i].z)};
    }
    const Vector3d centre = VectorScale_3d(VectorSum_3d(low, high), 0.5f);
    const float eps = fmaxf(VectorMagnitude_3d(VectorDiff_3d(high, low)), 1e-3f) * 1e-4f;
    Body3dPiece piece = {.shape = BODY3D_SHAPE_CONVEX, .offset = centre, .orientation = IDENTITY_QUATERNION};
    Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
    int corner_count = 0;
    for (int d = 0; d < 26 && corner_count < BODY3D_MAX_CONVEX_POINTS; d++)
    {
        int best = 0;
        float best_reach = -INFINITY;
        for (int i = 0; i < count; i++)
        {
            float reach = VectorDot_3d(points[i], directions[d]);
            if (reach > best_reach + eps)
            {
                best_reach = reach;
                best = i;
            }
        }
        const Vector3d corner = VectorDiff_3d(points[best], centre);
        bool known = false;
        for (int k = 0; k < corner_count && !known; k++)
        {
            known = VectorMagnitude_3d(VectorDiff_3d(corners[k], corner)) < eps;
        }
        if (!known)
        {
            corners[corner_count++] = corner;
        }
    }
    // Its solid in the shared store (none when the corners span no volume), then made once here only to check the piece
    // (the body is made with it afterwards).
    piece.convex = (corner_count >= 4) ? Body3dConvex_FromPoints(corners, corner_count) : BODY3D_NO_CONVEX;
    Body3dParams check = {.piece_count = 1, .orientation = IDENTITY_QUATERNION, .mass = 1.0f, .restitution = 0.0f,
                          .friction = 0.0f};
    check.pieces[0] = piece;
    Body3d made;
    if (piece.convex == BODY3D_NO_CONVEX || !Body3d_Make(&check, &made))
    {
        return false;
    }
    *out = piece;
    return true;
}

bool MeshFields_FitBody(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    MeshComponent *mesh = SelectedMesh();
    RenderMesh loaded;
    if (!body || !mesh || !MeshRegistry_Get(mesh->mesh_id, &loaded) || loaded.vertex_count < 3)
    {
        return false;
    }
    // Which segments have triangles: one piece each, or one piece round the whole mesh when there are more than a body
    // can have.
    int vertices_of[MESH_MAX_SEGMENTS] = {0};
    int used = 0;
    for (int p = 0; p < loaded.part_count; p++)
    {
        used += (vertices_of[loaded.parts[p].segment] == 0) ? 1 : 0;
        vertices_of[loaded.parts[p].segment] += loaded.parts[p].vertex_count;
    }
    const bool whole = used > BODY3D_MAX_PIECES;
    Vector3d *points = (Vector3d *)AllocateBytes((size_t)loaded.vertex_count * sizeof(Vector3d));
    const size_t scratch_bytes = ((size_t)loaded.vertex_count * 3 + 1) * sizeof(Vector2d);
    Vector2d *scratch = (Vector2d *)AllocateBytes(scratch_bytes);
    Body3dParams params = Body3d_ParamsOf(body);
    params.piece_count = 0;
    for (int s = 0; s < (whole ? 1 : loaded.segment_count); s++)
    {
        // This segment's vertices (all of them for the whole mesh), as drawn on the body at rest.
        int count = 0;
        for (int p = 0; p < loaded.part_count; p++)
        {
            const MeshPart *part = &loaded.parts[p];
            if (!whole && part->segment != s)
            {
                continue;
            }
            for (int v = part->first_vertex; v < part->first_vertex + part->vertex_count; v++)
            {
                points[count++] = MeshPointInBody(mesh, loaded.vertices[v].position);
            }
        }
        // A convex piece round the segment, or (when it is too flat for one) the tightest prism.
        if (count >= 3 && (FitConvexPiece(points, count, &params.pieces[params.piece_count]) ||
                           FitPrismPiece(points, count, scratch, &params.pieces[params.piece_count])))
        {
            // A piece fitted round one segment moves with it when the mesh is animated (one round the whole mesh
            // follows none: its segments move apart).
            params.pieces[params.piece_count].follows_segment = !whole;
            params.pieces[params.piece_count].segment = whole ? 0 : s;
            params.piece_count++;
        }
    }
    Deallocate((void **)&scratch, scratch_bytes);
    Deallocate((void **)&points, (size_t)loaded.vertex_count * sizeof(Vector3d));
    if (params.piece_count == 0)
    {
        return false;
    }
    // Rebuilt in place, from the body's current centre: the pieces land on the mesh as it is drawn, and the mesh keeps
    // its place while the body moves to its new centre of mass.
    return Body3dFields_RebuildInPlace(body, &params);
}