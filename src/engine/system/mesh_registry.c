/**********************************************************************************************
*
MESH REGISTRY MODULE (implementation)
*
The OBJ and MTL readers and the load-once store (see mesh_registry.h). Structured like the texture registry: one
file-local LArray of MeshRecord value structs, a one-shot initialisation guard and an idempotent shutdown. A record owns
two LArrays (its vertices and its parts) that are filled once while the file is read and never grow afterwards, so the
pointers MeshRegistry_Get hands out stay put even when the record array itself moves.
*
**********************************************************************************************/
#include "system/mesh_registry.h"

#include <ctype.h>  // isspace
#include <math.h>   // sqrtf, fminf, fmaxf
#include <stdio.h>  // fopen, snprintf
#include <stdlib.h> // strtol, strtof
#include <string.h> // strcmp, strncmp, strlen

#include "cJSON.h"                     // The rig file (.anim.json)
#include "collections/linear_array.h" // LArray
#include "memory/cmemory.h"           // AllocateBytes, Deallocate

// Most corners one face may have (a larger face is refused, with a warning).
#define OBJ_MAX_FACE_CORNERS 64
// Longest material name kept (longer names are cut, so two long names alike up to here share a material).
#define OBJ_MATERIAL_NAME_MAX 64

// One stored mesh. File-local: consumers hold only a MeshId.
typedef struct MeshRecord
{
    MeshId id;                           // Dense 1-based handle (array index + 1)
    char path[MESH_REGISTRY_PATH_MAX];   // Load path, for load-once de-duplication
    LArray vertices;                     // MeshVertex, three per triangle (owned)
    LArray parts;                        // MeshPart (owned)
    LArray segments;                     // MeshSegment (owned)
    LArray clips;                        // MeshClip (owned)
    LArray tracks;                       // MeshTrack (owned)
    LArray keys;                         // MeshKey (owned)
    Vector3d bounds_min;
    Vector3d bounds_max;
} MeshRecord;

// One MTL material while a file is read.
typedef struct ObjMaterial
{
    char name[OBJ_MATERIAL_NAME_MAX];
    ColourRgba colour; // Kd and d
    TextureId texture; // map_Kd
} ObjMaterial;

// The parsing state of one OBJ file: the shared position, texture-coordinate and normal lists the faces index into,
// the materials its mtllib files define, and the triangles and parts made so far.
typedef struct ObjReader
{
    const char *path; // For messages and for paths relative to the file
    LArray positions; // Vector3d
    LArray uvs;       // Vector2d
    LArray normals;   // Vector3d
    LArray materials; // ObjMaterial
    LArray vertices;  // MeshVertex (handed to the record on success)
    LArray parts;     // MeshPart (handed to the record on success)
    LArray segments;  // MeshSegment (handed to the record on success)
    // What the faces that follow are drawn with and belong to (the current part's, once it has triangles).
    int segment;
    TextureId texture;
    ColourRgba colour;
    int skipped;      // Faces or lines that could not be used (one warning at the end)
} ObjReader;

static LArray g_meshes = {0};
static bool g_initialised = false;

// ============================================================================
// Text helpers
// ============================================================================

// Read the whole file at `path` into a NUL-terminated buffer the caller frees with Deallocate(&buffer, *out_bytes).
// NULL when it cannot be opened or read.
static char *ReadWholeFile(const char *path, size_t *out_bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        return NULL;
    }
    char *buffer = NULL;
    long length = (fseek(file, 0, SEEK_END) == 0) ? ftell(file) : -1;
    if (length >= 0 && fseek(file, 0, SEEK_SET) == 0)
    {
        *out_bytes = (size_t)length + 1;
        buffer = (char *)AllocateBytes(*out_bytes);
        if (fread(buffer, 1, (size_t)length, file) != (size_t)length)
        {
            Deallocate((void **)&buffer, *out_bytes);
        }
        else
        {
            buffer[length] = '\0';
        }
    }
    fclose(file);
    return buffer;
}

// Skip spaces and tabs.
static const char *SkipBlanks(const char *text)
{
    while (*text == ' ' || *text == '\t')
    {
        text++;
    }
    return text;
}

// Whether the line `line` starts with keyword `word` followed by a blank (or the line's end).
static bool LineStartsWith(const char *line, const char *word, const char **out_rest)
{
    size_t length = strlen(word);
    if (strncmp(line, word, length) != 0 || (line[length] != '\0' && !isspace((unsigned char)line[length])))
    {
        return false;
    }
    *out_rest = SkipBlanks(line + length);
    return true;
}

// Copy the rest of a line (trailing blanks removed) into `out`, its backslashes turned into slashes (paths written on
// Windows). False when it is empty or too long.
static bool CopyLineValue(const char *rest, char *out, size_t out_bytes)
{
    size_t length = strlen(rest);
    while (length > 0 && isspace((unsigned char)rest[length - 1]))
    {
        length--;
    }
    if (length == 0 || length >= out_bytes)
    {
        return false;
    }
    for (size_t i = 0; i < length; i++)
    {
        out[i] = (rest[i] == '\\') ? '/' : rest[i];
    }
    out[length] = '\0';
    return true;
}

// `name` as a path relative to the folder of the file at `base` (unchanged when `base` has no folder or `name` is
// absolute). False when the result does not fit.
static bool PathBeside(const char *base, const char *name, char *out, size_t out_bytes)
{
    const char *slash = strrchr(base, '/');
    const char *backslash = strrchr(base, '\\');
    const char *end = (backslash > slash) ? backslash : slash;
    bool absolute = name[0] == '/' || (name[0] != '\0' && name[1] == ':');
    int written = (end && !absolute) ? snprintf(out, out_bytes, "%.*s/%s", (int)(end - base), base, name)
                                     : snprintf(out, out_bytes, "%s", name);
    return written >= 0 && (size_t)written < out_bytes;
}

// Read up to `count` floats from `text` into `out`; returns how many were read.
static int ReadFloats(const char *text, float *out, int count)
{
    int read = 0;
    while (read < count)
    {
        char *end = NULL;
        float value = strtof(text, &end);
        if (end == text)
        {
            break;
        }
        out[read++] = value;
        text = end;
    }
    return read;
}

// A 0 .. 1 channel as a byte.
static unsigned char ChannelByte(float value)
{
    return (unsigned char)(fminf(fmaxf(value, 0.0f), 1.0f) * 255.0f + 0.5f);
}

// ============================================================================
// MTL
// ============================================================================

// Read the materials of the MTL file `name` (relative to the OBJ) into the reader. A file that cannot be read is
// warned about and its materials stay plain (the faces using them are white).
static void ReadMaterialLibrary(ObjReader *reader, const char *name)
{
    char path[MESH_REGISTRY_PATH_MAX];
    size_t bytes = 0;
    char *text = PathBeside(reader->path, name, path, sizeof path) ? ReadWholeFile(path, &bytes) : NULL;
    if (!text)
    {
        LOG_WARN("Mesh '%s': material library '%s' could not be read", reader->path, name);
        return;
    }
    ObjMaterial *current = NULL;
    for (char *line = text; line && *line;)
    {
        // Cut the line at its end (either line ending), and step past it for the next.
        char *next = strpbrk(line, "\r\n");
        if (next)
        {
            *next++ = '\0';
        }
        const char *cursor = SkipBlanks(line);
        const char *rest = NULL;
        if (LineStartsWith(cursor, "newmtl", &rest))
        {
            ObjMaterial material = {.colour = {255, 255, 255, 255}, .texture = INVALID_TEXTURE_ID};
            CopyLineValue(rest, material.name, sizeof material.name);
            LArray_Push(&reader->materials, &material);
            current = (ObjMaterial *)LArray_Get(&reader->materials, reader->materials.count - 1);
        }
        else if (current && LineStartsWith(cursor, "Kd", &rest))
        {
            float kd[3] = {1.0f, 1.0f, 1.0f};
            if (ReadFloats(rest, kd, 3) == 3)
            {
                current->colour = (ColourRgba){ChannelByte(kd[0]), ChannelByte(kd[1]), ChannelByte(kd[2]),
                                               current->colour.a};
            }
        }
        else if (current && LineStartsWith(cursor, "d", &rest))
        {
            float opacity = 1.0f;
            if (ReadFloats(rest, &opacity, 1) == 1)
            {
                current->colour.a = ChannelByte(opacity);
            }
        }
        else if (current && LineStartsWith(cursor, "map_Kd", &rest))
        {
            // Options (-s, -o, ...) may come first: the file name is the last word then.
            const char *file_name = rest;
            if (rest[0] == '-')
            {
                const char *last_blank = strrchr(rest, ' ');
                file_name = last_blank ? last_blank + 1 : rest;
            }
            char texture_name[MESH_REGISTRY_PATH_MAX];
            char texture_path[MESH_REGISTRY_PATH_MAX];
            if (CopyLineValue(file_name, texture_name, sizeof texture_name) &&
                PathBeside(path, texture_name, texture_path, sizeof texture_path))
            {
                // The texture registry owns the texture; a failed load is logged there and the part stays plain.
                current->texture = TextureRegistry_LoadOrGet(texture_path);
            }
        }
        line = next;
    }
    Deallocate((void **)&text, bytes);
}

// ============================================================================
// OBJ
// ============================================================================

// Begin a new part for the faces that follow, with the reader's current segment, texture and colour: the current part
// takes them when it has no triangles yet, otherwise a new part starts after it.
static void StartPart(ObjReader *reader)
{
    MeshPart part = {.first_vertex = reader->vertices.count, .segment = reader->segment,
                     .texture = reader->texture, .colour = reader->colour};
    MeshPart *last = (MeshPart *)LArray_Get(&reader->parts, reader->parts.count - 1);
    if (last->vertex_count == 0)
    {
        *last = part;
    }
    else
    {
        LArray_Push(&reader->parts, &part);
    }
}

// Switch the faces that follow to material `name`. An unknown name gives plain white (with the reader's skip count
// raised).
static void UseMaterial(ObjReader *reader, const char *name)
{
    reader->texture = INVALID_TEXTURE_ID;
    reader->colour = (ColourRgba){255, 255, 255, 255};
    bool found = false;
    for (int i = 0; i < reader->materials.count && !found; i++)
    {
        const ObjMaterial *material = (const ObjMaterial *)LArray_Get(&reader->materials, i);
        if (strncmp(material->name, name, OBJ_MATERIAL_NAME_MAX - 1) == 0)
        {
            reader->colour = material->colour;
            reader->texture = material->texture;
            found = true;
        }
    }
    if (!found)
    {
        reader->skipped++;
    }
    StartPart(reader);
}

// The index of the segment named `name` in `segments`, or -1.
static int FindSegment(LArray *segments, const char *name)
{
    for (int i = 0; i < segments->count; i++)
    {
        if (strcmp(((const MeshSegment *)LArray_Get(segments, i))->name, name) == 0)
        {
            return i;
        }
    }
    return -1;
}

// Switch the faces that follow to the segment named `name` (an `o` or `g` line), adding it on first sight. Past
// MESH_MAX_SEGMENTS the faces stay in the current segment (with the skip count raised).
static void UseSegment(ObjReader *reader, const char *name)
{
    int index = FindSegment(&reader->segments, name);
    if (index < 0)
    {
        if (reader->segments.count >= MESH_MAX_SEGMENTS)
        {
            reader->skipped++;
            return;
        }
        MeshSegment segment = {.parent = -1};
        snprintf(segment.name, sizeof segment.name, "%s", name);
        LArray_Push(&reader->segments, &segment);
        index = reader->segments.count - 1;
    }
    reader->segment = index;
    StartPart(reader);
}
// One OBJ index (1-based, or negative counting back from the end of a list of `count`) as a 0-based index, or -1 when
// it is out of range.
static int ResolveIndex(long index, int count)
{
    long resolved = (index > 0) ? index - 1 : (index < 0 ? count + index : -1);
    return (resolved >= 0 && resolved < count) ? (int)resolved : -1;
}

// One face corner as indices into the reader's lists (-1 for an absent texture coordinate or normal).
typedef struct ObjCorner
{
    int position;
    int uv;
    int normal;
} ObjCorner;

// Parse one face corner "p", "p/t", "p//n" or "p/t/n" at *cursor (advanced past it). False for a malformed corner or a
// position index out of range.
static bool ParseCorner(const ObjReader *reader, const char **cursor, ObjCorner *out)
{
    char *end = NULL;
    long position = strtol(*cursor, &end, 10);
    if (end == *cursor)
    {
        return false;
    }
    *out = (ObjCorner){ResolveIndex(position, reader->positions.count), -1, -1};
    if (*end == '/')
    {
        const char *uv_text = end + 1;
        long uv = strtol(uv_text, &end, 10);
        if (end != uv_text)
        {
            out->uv = ResolveIndex(uv, reader->uvs.count);
        }
        else
        {
            end = (char *)uv_text; // "p//n": no texture coordinate
        }
        if (*end == '/')
        {
            const char *normal_text = end + 1;
            long normal = strtol(normal_text, &end, 10);
            if (end != normal_text)
            {
                out->normal = ResolveIndex(normal, reader->normals.count);
            }
        }
    }
    *cursor = end;
    return out->position >= 0;
}

// The vertex of corner `corner`, with `flat_normal` when the corner has no normal of its own.
static MeshVertex CornerVertex(ObjReader *reader, ObjCorner corner, Vector3d flat_normal)
{
    MeshVertex vertex = {.position = *(const Vector3d *)LArray_Get(&reader->positions, corner.position),
                         .normal = flat_normal};
    if (corner.normal >= 0)
    {
        vertex.normal = VectorNormalize_3d(*(const Vector3d *)LArray_Get(&reader->normals, corner.normal));
    }
    if (corner.uv >= 0)
    {
        Vector2d uv = *(const Vector2d *)LArray_Get(&reader->uvs, corner.uv);
        vertex.uv = (Vector2d){uv.x, 1.0f - uv.y}; // OBJ's v runs up the image; the texture's rows run down
    }
    return vertex;
}

// Parse an "f" line's corners and add its triangles (a fan from the first corner) to the current part. A face with a
// bad corner, fewer than three or more than OBJ_MAX_FACE_CORNERS corners is skipped; so is a fan triangle with no area
// (its flat normal is undefined).
static void AddFace(ObjReader *reader, const char *rest)
{
    ObjCorner corners[OBJ_MAX_FACE_CORNERS];
    int count = 0;
    const char *cursor = SkipBlanks(rest);
    while (*cursor && !isspace((unsigned char)*cursor) && count < OBJ_MAX_FACE_CORNERS)
    {
        if (!ParseCorner(reader, &cursor, &corners[count++]))
        {
            reader->skipped++;
            return;
        }
        cursor = SkipBlanks(cursor);
    }
    if (count < 3 || *cursor)
    {
        reader->skipped++;
        return;
    }
    MeshPart *part = (MeshPart *)LArray_Get(&reader->parts, reader->parts.count - 1);
    for (int i = 1; i + 1 < count; i++)
    {
        const ObjCorner triangle[3] = {corners[0], corners[i], corners[i + 1]};
        Vector3d a = *(const Vector3d *)LArray_Get(&reader->positions, triangle[0].position);
        Vector3d b = *(const Vector3d *)LArray_Get(&reader->positions, triangle[1].position);
        Vector3d c = *(const Vector3d *)LArray_Get(&reader->positions, triangle[2].position);
        Vector3d cross = VectorCross_3d(VectorDiff_3d(b, a), VectorDiff_3d(c, a));
        float length = VectorMagnitude_3d(cross);
        if (!(length > 1e-12f))
        {
            continue; // No area
        }
        Vector3d flat_normal = VectorScale_3d(cross, 1.0f / length);
        for (int k = 0; k < 3; k++)
        {
            MeshVertex vertex = CornerVertex(reader, triangle[k], flat_normal);
            LArray_Push(&reader->vertices, &vertex);
        }
        part = (MeshPart *)LArray_Get(&reader->parts, reader->parts.count - 1); // (Pushing vertices never moves parts)
        part->vertex_count += 3;
    }
}

// Parse the OBJ text `text` into the reader.
static void ParseObj(ObjReader *reader, char *text)
{
    for (char *line = text; line && *line;)
    {
        char *next = strpbrk(line, "\r\n");
        if (next)
        {
            *next++ = '\0';
        }
        const char *cursor = SkipBlanks(line);
        const char *rest = NULL;
        float values[3] = {0.0f, 0.0f, 0.0f};
        if (LineStartsWith(cursor, "v", &rest))
        {
            if (ReadFloats(rest, values, 3) == 3)
            {
                Vector3d position = {values[0], values[1], values[2]};
                LArray_Push(&reader->positions, &position);
            }
            else
            {
                reader->skipped++;
            }
        }
        else if (LineStartsWith(cursor, "vt", &rest))
        {
            Vector2d uv = {0.0f, 0.0f};
            if (ReadFloats(rest, values, 2) >= 1)
            {
                uv = (Vector2d){values[0], values[1]};
            }
            LArray_Push(&reader->uvs, &uv); // Kept even when unreadable, so later indices still line up
        }
        else if (LineStartsWith(cursor, "vn", &rest))
        {
            Vector3d normal = {0.0f, 0.0f, 1.0f};
            if (ReadFloats(rest, values, 3) == 3)
            {
                normal = (Vector3d){values[0], values[1], values[2]};
            }
            LArray_Push(&reader->normals, &normal);
        }
        else if (LineStartsWith(cursor, "f", &rest))
        {
            AddFace(reader, rest);
        }
        else if (LineStartsWith(cursor, "usemtl", &rest))
        {
            char name[OBJ_MATERIAL_NAME_MAX];
            if (CopyLineValue(rest, name, sizeof name))
            {
                UseMaterial(reader, name);
            }
        }
        else if (LineStartsWith(cursor, "o", &rest) || LineStartsWith(cursor, "g", &rest))
        {
            // An object or group: its faces are one rigid segment (a group line with no name is the unnamed one).
            char name[MESH_NAME_MAX] = "";
            CopyLineValue(rest, name, sizeof name);
            UseSegment(reader, name);
        }
        else if (LineStartsWith(cursor, "mtllib", &rest))
        {
            char name[MESH_REGISTRY_PATH_MAX];
            if (CopyLineValue(rest, name, sizeof name))
            {
                ReadMaterialLibrary(reader, name);
            }
        }
        line = next;
    }
}

// Free the reader's working lists; `keep_mesh` leaves its vertices, parts and segments (handed to a record) alone.
static void DisposeReader(ObjReader *reader, bool keep_mesh)
{
    ClearLArray(&reader->positions);
    ClearLArray(&reader->uvs);
    ClearLArray(&reader->normals);
    ClearLArray(&reader->materials);
    if (!keep_mesh)
    {
        ClearLArray(&reader->vertices);
        ClearLArray(&reader->parts);
        ClearLArray(&reader->segments);
    }
}

// Give each segment its default pivot: the centre of the box round its own vertices (a segment with none keeps 0, 0, 0).
static void SetDefaultPivots(LArray *segments, const LArray *parts, const LArray *vertices)
{
    Vector3d low[MESH_MAX_SEGMENTS];
    Vector3d high[MESH_MAX_SEGMENTS];
    bool seen[MESH_MAX_SEGMENTS] = {false};
    const MeshVertex *vertex = (const MeshVertex *)vertices->items;
    for (int p = 0; p < parts->count; p++)
    {
        const MeshPart *part = &((const MeshPart *)parts->items)[p];
        for (int v = part->first_vertex; v < part->first_vertex + part->vertex_count; v++)
        {
            Vector3d point = vertex[v].position;
            int s = part->segment;
            if (!seen[s])
            {
                low[s] = high[s] = point;
                seen[s] = true;
            }
            low[s] = (Vector3d){fminf(low[s].x, point.x), fminf(low[s].y, point.y), fminf(low[s].z, point.z)};
            high[s] = (Vector3d){fmaxf(high[s].x, point.x), fmaxf(high[s].y, point.y), fmaxf(high[s].z, point.z)};
        }
    }
    for (int s = 0; s < segments->count; s++)
    {
        MeshSegment *segment = (MeshSegment *)LArray_Get(segments, s);
        segment->pivot = seen[s] ? VectorScale_3d(VectorSum_3d(low[s], high[s]), 0.5f) : ZERO_VECTOR_3D;
    }
}

// ============================================================================
// Rig and clips (.anim.json)
// ============================================================================

// The [x, y, z] array `item` into *out; `fallback` when it is NULL. False when it is present but not three numbers.
static bool ReadJsonVec3(const cJSON *item, Vector3d fallback, Vector3d *out)
{
    if (!item)
    {
        *out = fallback;
        return true;
    }
    if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) != 3)
    {
        return false;
    }
    float v[3];
    for (int i = 0; i < 3; i++)
    {
        const cJSON *number = cJSON_GetArrayItem(item, i);
        if (!cJSON_IsNumber(number))
        {
            return false;
        }
        v[i] = (float)number->valuedouble;
    }
    *out = (Vector3d){v[0], v[1], v[2]};
    return true;
}

// The rig file of the OBJ at `obj_path`: its name with a final ".obj" (any case) replaced by ".anim.json", or with
// ".anim.json" added. False when it does not fit.
static bool RigPathOf(const char *obj_path, char *out, size_t out_bytes)
{
    size_t length = strlen(obj_path);
    size_t stem = length;
    if (length >= 4 && obj_path[length - 4] == '.' && (obj_path[length - 3] | 32) == 'o' &&
        (obj_path[length - 2] | 32) == 'b' && (obj_path[length - 1] | 32) == 'j')
    {
        stem = length - 4;
    }
    int written = snprintf(out, out_bytes, "%.*s.anim.json", (int)stem, obj_path);
    return written >= 0 && (size_t)written < out_bytes;
}

// Read the "segments" object: each named segment's pivot and parent. Unknown names and bad values are warned about.
static void ReadRigSegments(const char *rig_path, const cJSON *json, LArray *segments)
{
    for (const cJSON *entry = json ? json->child : NULL; entry; entry = entry->next)
    {
        int index = entry->string ? FindSegment(segments, entry->string) : -1;
        if (index < 0 || !cJSON_IsObject(entry))
        {
            LOG_WARN("Mesh rig '%s': no segment '%s' in the mesh", rig_path, entry->string ? entry->string : "?");
            continue;
        }
        MeshSegment *segment = (MeshSegment *)LArray_Get(segments, index);
        if (!ReadJsonVec3(cJSON_GetObjectItemCaseSensitive(entry, "pivot"), segment->pivot, &segment->pivot))
        {
            LOG_WARN("Mesh rig '%s': segment '%s' has a bad pivot", rig_path, segment->name);
        }
        const cJSON *parent = cJSON_GetObjectItemCaseSensitive(entry, "parent");
        if (cJSON_IsString(parent) && parent->valuestring[0] != '\0')
        {
            int parent_index = FindSegment(segments, parent->valuestring);
            if (parent_index < 0 || parent_index == index)
            {
                LOG_WARN("Mesh rig '%s': segment '%s' has an unknown parent '%s'", rig_path, segment->name,
                         parent->valuestring);
            }
            else
            {
                segment->parent = parent_index;
            }
        }
    }
    // Break any loop of parents (a segment that is its own ancestor would never be placed): walking up from each
    // segment must end within the segment count.
    for (int s = 0; s < segments->count; s++)
    {
        int steps = 0;
        int at = s;
        while (at >= 0 && steps <= segments->count)
        {
            at = ((const MeshSegment *)LArray_Get(segments, at))->parent;
            steps++;
        }
        if (at >= 0)
        {
            MeshSegment *segment = (MeshSegment *)LArray_Get(segments, s);
            LOG_WARN("Mesh rig '%s': segment '%s' is in a loop of parents; it follows none", rig_path, segment->name);
            segment->parent = -1;
        }
    }
}

// Read one track's keys (a JSON array) into `keys`, in time order. Returns how many were read (bad keys are skipped).
static int ReadTrackKeys(const char *rig_path, const cJSON *array, LArray *keys)
{
    const int first = keys->count;
    const float radians_per_degree = PI / 180.0f;
    for (const cJSON *item = cJSON_IsArray(array) ? array->child : NULL; item; item = item->next)
    {
        const cJSON *time = cJSON_GetObjectItemCaseSensitive(item, "t");
        MeshKey key = {0};
        Vector3d degrees;
        if (!cJSON_IsNumber(time) ||
            !ReadJsonVec3(cJSON_GetObjectItemCaseSensitive(item, "turn"), ZERO_VECTOR_3D, &degrees) ||
            !ReadJsonVec3(cJSON_GetObjectItemCaseSensitive(item, "move"), ZERO_VECTOR_3D, &key.move))
        {
            LOG_WARN("Mesh rig '%s': a key needs \"t\" and three-number \"turn\" / \"move\"; skipped", rig_path);
            continue;
        }
        key.time = (float)time->valuedouble;
        key.turn = VectorScale_3d(degrees, radians_per_degree);
        // Insertion into time order (a track has a handful of keys).
        LArray_Push(keys, &key);
        MeshKey *list = (MeshKey *)keys->items;
        for (int i = keys->count - 1; i > first && list[i - 1].time > list[i].time; i--)
        {
            MeshKey swap = list[i - 1];
            list[i - 1] = list[i];
            list[i] = swap;
        }
    }
    return keys->count - first;
}

// Read the "clips" array into clips, tracks and keys. A clip with no name or a length that is not above 0 is skipped.
static void ReadRigClips(const char *rig_path, const cJSON *json, const LArray *segments, LArray *clips, LArray *tracks,
                         LArray *keys)
{
    for (const cJSON *item = cJSON_IsArray(json) ? json->child : NULL; item; item = item->next)
    {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
        const cJSON *length = cJSON_GetObjectItemCaseSensitive(item, "length");
        const cJSON *loop = cJSON_GetObjectItemCaseSensitive(item, "loop");
        if (!cJSON_IsString(name) || name->valuestring[0] == '\0' || !cJSON_IsNumber(length) ||
            !(length->valuedouble > 0.0))
        {
            LOG_WARN("Mesh rig '%s': a clip needs a \"name\" and a \"length\" above 0; skipped", rig_path);
            continue;
        }
        MeshClip clip = {.length = (float)length->valuedouble, .loop = !cJSON_IsFalse(loop),
                         .first_track = tracks->count};
        snprintf(clip.name, sizeof clip.name, "%s", name->valuestring);
        const cJSON *track_set = cJSON_GetObjectItemCaseSensitive(item, "tracks");
        for (const cJSON *entry = cJSON_IsObject(track_set) ? track_set->child : NULL; entry; entry = entry->next)
        {
            int segment = entry->string ? FindSegment((LArray *)segments, entry->string) : -1;
            if (segment < 0)
            {
                LOG_WARN("Mesh rig '%s': clip '%s' animates an unknown segment '%s'", rig_path, clip.name,
                         entry->string ? entry->string : "?");
                continue;
            }
            MeshTrack track = {.segment = segment, .first_key = keys->count};
            track.key_count = ReadTrackKeys(rig_path, entry, keys);
            if (track.key_count > 0)
            {
                LArray_Push(tracks, &track);
            }
        }
        clip.track_count = tracks->count - clip.first_track;
        LArray_Push(clips, &clip);
    }
}

// Read the rig file of the OBJ at `obj_path` (RigPathOf), when it exists: segment pivots and parents into `segments`,
// and the clips, tracks and keys. A missing file is no rig; a malformed one is warned about and adds nothing.
static void ReadRig(const char *obj_path, LArray *segments, LArray *clips, LArray *tracks, LArray *keys)
{
    char rig_path[MESH_REGISTRY_PATH_MAX];
    size_t bytes = 0;
    char *text = RigPathOf(obj_path, rig_path, sizeof rig_path) ? ReadWholeFile(rig_path, &bytes) : NULL;
    if (!text)
    {
        return;
    }
    cJSON *json = cJSON_Parse(text);
    Deallocate((void **)&text, bytes);
    if (!cJSON_IsObject(json))
    {
        LOG_WARN("Mesh rig '%s' is not a JSON object; the mesh has no clips", rig_path);
        cJSON_Delete(json);
        return;
    }
    ReadRigSegments(rig_path, cJSON_GetObjectItemCaseSensitive(json, "segments"), segments);
    ReadRigClips(rig_path, cJSON_GetObjectItemCaseSensitive(json, "clips"), segments, clips, tracks, keys);
    cJSON_Delete(json);
}

// Read the OBJ at `path` (and its rig) into a new record (its id not yet set). False (nothing kept) when it cannot be
// read or makes no triangles.
static bool LoadObj(const char *path, MeshRecord *out)
{
    size_t bytes = 0;
    char *text = ReadWholeFile(path, &bytes);
    if (!text)
    {
        LOG_ERROR("MeshRegistry: '%s' could not be read", path);
        return false;
    }
    ObjReader reader = {.path = path,
                        .positions = MakeLArray(256, sizeof(Vector3d)),
                        .uvs = MakeLArray(256, sizeof(Vector2d)),
                        .normals = MakeLArray(256, sizeof(Vector3d)),
                        .materials = MakeLArray(4, sizeof(ObjMaterial)),
                        .vertices = MakeLArray(768, sizeof(MeshVertex)),
                        .parts = MakeLArray(4, sizeof(MeshPart)),
                        .segments = MakeLArray(4, sizeof(MeshSegment)),
                        .segment = 0,
                        .texture = INVALID_TEXTURE_ID,
                        .colour = {255, 255, 255, 255}};
    // The faces before any usemtl are plain white, and before any o / g in the unnamed segment 0.
    MeshSegment unnamed = {.name = "", .parent = -1};
    LArray_Push(&reader.segments, &unnamed);
    MeshPart first = {.first_vertex = 0, .segment = 0, .colour = {255, 255, 255, 255}, .texture = INVALID_TEXTURE_ID};
    LArray_Push(&reader.parts, &first);
    ParseObj(&reader, text);
    Deallocate((void **)&text, bytes);

    // Drop the parts left with no triangles (a usemtl or o followed by nothing), keeping the rest in order.
    int kept = 0;
    for (int i = 0; i < reader.parts.count; i++)
    {
        const MeshPart *part = (const MeshPart *)LArray_Get(&reader.parts, i);
        if (part->vertex_count > 0)
        {
            ((MeshPart *)reader.parts.items)[kept++] = *part;
        }
    }
    reader.parts.count = kept;
    if (reader.skipped > 0)
    {
        LOG_WARN("Mesh '%s': %d line(s) or face(s) could not be used", path, reader.skipped);
    }
    if (reader.vertices.count == 0)
    {
        LOG_ERROR("MeshRegistry: '%s' has no triangles", path);
        DisposeReader(&reader, false);
        return false;
    }

    // The bounds round every vertex.
    const MeshVertex *vertices = (const MeshVertex *)reader.vertices.items;
    Vector3d low = vertices[0].position;
    Vector3d high = vertices[0].position;
    for (int i = 1; i < reader.vertices.count; i++)
    {
        Vector3d p = vertices[i].position;
        low = (Vector3d){fminf(low.x, p.x), fminf(low.y, p.y), fminf(low.z, p.z)};
        high = (Vector3d){fmaxf(high.x, p.x), fmaxf(high.y, p.y), fmaxf(high.z, p.z)};
    }
    *out = (MeshRecord){.vertices = reader.vertices,
                        .parts = reader.parts,
                        .segments = reader.segments,
                        .clips = MakeLArray(2, sizeof(MeshClip)),
                        .tracks = MakeLArray(4, sizeof(MeshTrack)),
                        .keys = MakeLArray(8, sizeof(MeshKey)),
                        .bounds_min = low,
                        .bounds_max = high};
    snprintf(out->path, sizeof out->path, "%s", path);
    DisposeReader(&reader, true);
    SetDefaultPivots(&out->segments, &out->parts, &out->vertices);
    ReadRig(path, &out->segments, &out->clips, &out->tracks, &out->keys);
    return true;
}
// ============================================================================
// Registry
// ============================================================================

MeshId MeshRegistry_LoadOrGet(const char *path)
{
    if (!path || !path[0])
    {
        LOG_ERROR("MeshRegistry_LoadOrGet: NULL or empty path");
        return INVALID_MESH_ID;
    }
    if (strlen(path) >= MESH_REGISTRY_PATH_MAX)
    {
        LOG_ERROR("MeshRegistry_LoadOrGet: path too long '%s'", path);
        return INVALID_MESH_ID;
    }
    if (!g_initialised)
    {
        g_meshes = MakeLArray(4, sizeof(MeshRecord));
        g_initialised = true;
    }
    // Load-once: a linear scan, as the texture registry (there are only a handful of meshes).
    for (int i = 0; i < g_meshes.count; i++)
    {
        const MeshRecord *record = (const MeshRecord *)LArray_Get(&g_meshes, i);
        if (strcmp(record->path, path) == 0)
        {
            return record->id;
        }
    }
    MeshRecord record;
    if (!LoadObj(path, &record))
    {
        return INVALID_MESH_ID;
    }
    record.id = (MeshId)(g_meshes.count + 1);
    LArray_Push(&g_meshes, &record);
    return record.id;
}

// The record of `id`, or NULL for the sentinel or an unknown id.
static MeshRecord *RecordOf(MeshId id)
{
    int index = (int)id - 1;
    return (g_initialised && id != INVALID_MESH_ID && index < g_meshes.count) ? (MeshRecord *)LArray_Get(&g_meshes, index)
                                                                               : NULL;
}

bool MeshRegistry_Get(MeshId id, RenderMesh *out)
{
    const MeshRecord *record = RecordOf(id);
    if (!record || !out)
    {
        return false;
    }
    *out = (RenderMesh){.vertices = (const MeshVertex *)record->vertices.items,
                        .vertex_count = record->vertices.count,
                        .parts = (const MeshPart *)record->parts.items,
                        .part_count = record->parts.count,
                        .segments = (const MeshSegment *)record->segments.items,
                        .segment_count = record->segments.count,
                        .clips = (const MeshClip *)record->clips.items,
                        .clip_count = record->clips.count,
                        .tracks = (const MeshTrack *)record->tracks.items,
                        .keys = (const MeshKey *)record->keys.items,
                        .bounds_min = record->bounds_min,
                        .bounds_max = record->bounds_max};
    return true;
}

const char *MeshRegistry_GetPath(MeshId id)
{
    const MeshRecord *record = RecordOf(id);
    return record ? record->path : NULL;
}

int RenderMesh_FindClip(const RenderMesh *mesh, const char *name)
{
    for (int i = 0; mesh && name && name[0] && i < mesh->clip_count; i++)
    {
        if (strcmp(mesh->clips[i].name, name) == 0)
        {
            return i;
        }
    }
    return -1;
}

// The turn and move of `track` at `time`: the nearest key before the first or after the last, else the straight-line
// blend of the two keys round it.
static void SampleTrack(const RenderMesh *mesh, const MeshTrack *track, float time, Vector3d *out_turn,
                        Vector3d *out_move)
{
    const MeshKey *keys = &mesh->keys[track->first_key];
    const int count = track->key_count;
    if (time <= keys[0].time || count == 1)
    {
        *out_turn = keys[0].turn;
        *out_move = keys[0].move;
        return;
    }
    if (time >= keys[count - 1].time)
    {
        *out_turn = keys[count - 1].turn;
        *out_move = keys[count - 1].move;
        return;
    }
    int next = 1;
    while (keys[next].time < time)
    {
        next++;
    }
    const MeshKey *a = &keys[next - 1];
    const MeshKey *b = &keys[next];
    const float span = b->time - a->time;
    const float f = (span > 0.0f) ? (time - a->time) / span : 1.0f;
    *out_turn = VectorSum_3d(a->turn, VectorScale_3d(VectorDiff_3d(b->turn, a->turn), f));
    *out_move = VectorSum_3d(a->move, VectorScale_3d(VectorDiff_3d(b->move, a->move), f));
}

// The pose of segment `s` with its parents' applied: out[s] = parent's pose after its own local one (a point goes
// through the local pose, then the parent's). `done` marks the segments already worked out.
static void ResolvePose(const RenderMesh *mesh, int s, const MeshSegmentPose *local, MeshSegmentPose *out, bool *done)
{
    if (done[s])
    {
        return;
    }
    const int parent = mesh->segments[s].parent;
    out[s] = local[s];
    if (parent >= 0)
    {
        ResolvePose(mesh, parent, local, out, done); // Parents never loop (broken at load)
        out[s].rotation = Quaternion_Multiply(out[parent].rotation, local[s].rotation);
        out[s].translation = VectorSum_3d(Quaternion_RotateVector(out[parent].rotation, local[s].translation),
                                          out[parent].translation);
    }
    done[s] = true;
}

void RenderMesh_Pose(const RenderMesh *mesh, int clip, float time, MeshSegmentPose out_poses[MESH_MAX_SEGMENTS])
{
    // Every segment's own pose: at rest, unless the clip has a track for it, which turns it about its pivot and moves
    // it (p -> q (p - pivot) + pivot + move, so the translation is pivot + move - q pivot).
    MeshSegmentPose local[MESH_MAX_SEGMENTS];
    bool done[MESH_MAX_SEGMENTS] = {false};
    const MeshSegmentPose rest = {.rotation = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f}, .translation = ZERO_VECTOR_3D};
    for (int s = 0; s < mesh->segment_count; s++)
    {
        local[s] = rest;
    }
    if (clip >= 0 && clip < mesh->clip_count)
    {
        const MeshClip *c = &mesh->clips[clip];
        for (int t = c->first_track; t < c->first_track + c->track_count; t++)
        {
            const MeshTrack *track = &mesh->tracks[t];
            Vector3d turn, move;
            SampleTrack(mesh, track, time, &turn, &move);
            const Vector3d pivot = mesh->segments[track->segment].pivot;
            const Quaternion3d q = Quaternion_FromTurns(turn);
            local[track->segment] = (MeshSegmentPose){
                .rotation = q,
                .translation = VectorDiff_3d(VectorSum_3d(pivot, move), Quaternion_RotateVector(q, pivot))};
        }
    }
    for (int s = 0; s < mesh->segment_count; s++)
    {
        ResolvePose(mesh, s, local, out_poses, done);
    }
}

void MeshRegistry_Shutdown(void)
{
    if (!g_initialised)
    {
        return;
    }
    for (int i = 0; i < g_meshes.count; i++)
    {
        MeshRecord *record = (MeshRecord *)LArray_Get(&g_meshes, i);
        ClearLArray(&record->vertices);
        ClearLArray(&record->parts);
        ClearLArray(&record->segments);
        ClearLArray(&record->clips);
        ClearLArray(&record->tracks);
        ClearLArray(&record->keys);
    }
    ClearLArray(&g_meshes);
    g_meshes = (LArray){0};
    g_initialised = false;
}