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

// Switch the faces that follow to material `name`: the current part takes it when it has no triangles yet, otherwise
// a new part starts. An unknown name gives a plain white part (with the reader's skip count raised).
static void UseMaterial(ObjReader *reader, const char *name)
{
    MeshPart part = {.first_vertex = reader->vertices.count, .colour = {255, 255, 255, 255},
                     .texture = INVALID_TEXTURE_ID};
    bool found = false;
    for (int i = 0; i < reader->materials.count && !found; i++)
    {
        const ObjMaterial *material = (const ObjMaterial *)LArray_Get(&reader->materials, i);
        if (strncmp(material->name, name, OBJ_MATERIAL_NAME_MAX - 1) == 0)
        {
            part.colour = material->colour;
            part.texture = material->texture;
            found = true;
        }
    }
    if (!found)
    {
        reader->skipped++;
    }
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

// Free the reader's working lists; `keep_mesh` leaves its vertices and parts (handed to a record) alone.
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
    }
}

// Read the OBJ at `path` into a new record (its id not yet set). False (nothing kept) when it cannot be read or makes
// no triangles.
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
                        .parts = MakeLArray(4, sizeof(MeshPart))};
    // The faces before any usemtl are plain white.
    MeshPart first = {.first_vertex = 0, .colour = {255, 255, 255, 255}, .texture = INVALID_TEXTURE_ID};
    LArray_Push(&reader.parts, &first);
    ParseObj(&reader, text);
    Deallocate((void **)&text, bytes);

    // Drop the parts left with no triangles (a usemtl followed by nothing), keeping the rest in order.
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
    *out = (MeshRecord){.vertices = reader.vertices, .parts = reader.parts, .bounds_min = low, .bounds_max = high};
    snprintf(out->path, sizeof out->path, "%s", path);
    DisposeReader(&reader, true);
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
                  .bounds_min = record->bounds_min,
                  .bounds_max = record->bounds_max};
    return true;
}

const char *MeshRegistry_GetPath(MeshId id)
{
    const MeshRecord *record = RecordOf(id);
    return record ? record->path : NULL;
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
    }
    ClearLArray(&g_meshes);
    g_meshes = (LArray){0};
    g_initialised = false;
}
