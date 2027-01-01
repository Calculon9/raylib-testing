/**********************************************************************************************
*
TEXTURE REGISTRY MODULE (implementation)
*
Holds loaded GPU textures in a single file-local LArray of TextureRecord value structs, structured
line-for-line like entity_catalogue.c (file-local LArray, a g_initialised one-shot guard, idempotent
shutdown, graceful-empty accessors). The array's backing buffer is shallow-dispose; each record's
Texture2D is a GPU handle released EXPLICITLY by UnloadTexture in Shutdown, not by DisposeLArray.
*
OWNERSHIP: the registry is the SOLE owner of every Texture2D (see texture_registry.h). Exactly one
UnloadTexture per LoadTexture, all in TextureRegistry_Shutdown, which must run while the GL context
is still open. Get returns a borrowed pointer that the caller never frees.
*
**********************************************************************************************/
#include "resources/texture_registry.h"

#include <stdbool.h>
#include <stdio.h>  // snprintf
#include <string.h> // strcmp

#include "collections/linear_array.h" // LArray and its API
#include "common/common.h"            // LOG_ERROR
#include "filesystem/filesystem.h"    // FS_FileExists (the legacy texture folder)
#include "rlgl.h"                     // rlTextureParameters (mipmapped sampling)

// ============================================================================
// Registry storage (module-owned)
// ============================================================================

// Flat array of TextureRecord value structs, backed by a single heap buffer (the LArray's items
// block). Shallow-dispose of the array; each record's Texture2D is a GPU handle released
// explicitly by UnloadTexture in Shutdown, not by DisposeLArray.
static LArray g_textures = {0};
// Guards the one-shot init and the one-shot (idempotent) shutdown.
static bool g_initialised = false;

// One registry record. File-local, not exposed: consumers hold only a TextureId handle.
typedef struct TextureRecord
{
    TextureId id;                              // Dense 1-based handle (array index + 1).
    Texture2D texture;                         // Owned GPU texture; sole owner is the registry.
    char      path[TEXTURE_REGISTRY_PATH_MAX]; // Load path, for load-once de-duplication.
    int       width;                           // Cached texture.width at load (convenience).
    int       height;                          // Cached texture.height at load.
    bool      mipmapped;                       // TextureRegistry_EnableMipmaps has run for it.
} TextureRecord;

// ============================================================================
// Generated textures (reserved "@" names)
// ============================================================================
// A path starting with '@' names a texture made here instead of read from a file, so a textures slot or a tile can use
// it like any other (and it is saved by its name). The only one so far is grain:
//   "@grain"          a tiling noise texture, white with darker speckle (amount 0.25);
//   "@grain:<amount>" the same with the speckle's strength from 0 (none) to 1 (down to black).
// The texture is white where there is no speckle, so the slot's tint is the surface's colour and the grain darkens it.
// It is GRAIN_TEXTURE_SIZE texels square, sampled with point filtering and repeated, so with TILE mapping one grain is
// tile_size / GRAIN_TEXTURE_SIZE world units across; it is fixed to the surface (static, and it moves with the body).

#define GRAIN_TEXTURE_SIZE 64
#define GRAIN_DEFAULT_AMOUNT 0.25f

// A well-mixed 0 .. 1 value for texel (x, y): an integer hash, so the pattern is the same every run (no rand state).
static float GrainHash(uint32_t x, uint32_t y)
{
    uint32_t h = x * 73856093u ^ y * 19349663u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return (float)(h & 0xFFFFu) / 65535.0f;
}

// The CELL LOOKS: one matter cell's worth of texture (a matter quad repeats it once per cell), white so a material's
// colour tints it, CELL_TEXTURE_SIZE texels square:
//   "@cell:edge"  a dark rim one texel wide round the cell, so every cell is outlined;
//   "@cell:bevel" light top and left edges and dark bottom and right ones, so each cell looks raised;
//   "@cell:dot"   a dark round dot in the middle of a plain cell;
//   "@cell:plain" plain white (a colour on its own).
#define CELL_TEXTURE_SIZE 16

// The level (0 .. 255) of texel (x, y) of the cell look `style` (see above); -1 for an unknown style.
static int CellLookLevel(const char *style, int x, int y)
{
    const int last = CELL_TEXTURE_SIZE - 1;
    if (!strcmp(style, "edge"))
    {
        return (x == 0 || y == 0 || x == last || y == last) ? 150 : 255;
    }
    if (!strcmp(style, "bevel"))
    {
        if (y <= 1 || x <= 1)
        {
            return (y > last - 2 || x > last - 2) ? 215 : 255; // Light top and left (the corners blend)
        }
        return (y >= last - 1 || x >= last - 1) ? 160 : 225;  // Dark bottom and right; the face a step down
    }
    if (!strcmp(style, "plain"))
    {
        return 255; // A plain white cell: the colour alone (the 2D view's look without a texture)
    }
    if (!strcmp(style, "dot"))
    {
        const float dx = (float)x + 0.5f - (CELL_TEXTURE_SIZE * 0.5f), dy = (float)y + 0.5f - (CELL_TEXTURE_SIZE * 0.5f);
        return ((dx * dx) + (dy * dy) <= 9.0f) ? 165 : 255; // A dot of radius 3 texels
    }
    return -1;
}

// Make the cell look `style` (CellLookLevel), or a texture with id 0 for an unknown style.
static Texture2D GenerateCellLook(const char *style)
{
    Texture2D none = {0};
    if (CellLookLevel(style, 0, 0) < 0)
    {
        LOG_ERROR("TextureRegistry: unknown cell look '@cell:%s' (use edge, bevel or dot)", style);
        return none;
    }
    Image image = GenImageColor(CELL_TEXTURE_SIZE, CELL_TEXTURE_SIZE, WHITE);
    Color *pixels = (Color *)image.data;
    for (int y = 0; y < CELL_TEXTURE_SIZE; y++)
    {
        for (int x = 0; x < CELL_TEXTURE_SIZE; x++)
        {
            const unsigned char level = (unsigned char)CellLookLevel(style, x, y);
            pixels[y * CELL_TEXTURE_SIZE + x] = (Color){level, level, level, 255};
        }
    }
    Texture2D texture = LoadTextureFromImage(image);
    UnloadImage(image);
    if (texture.id != 0)
    {
        SetTextureFilter(texture, TEXTURE_FILTER_POINT); // Crisp texels
        SetTextureWrap(texture, TEXTURE_WRAP_REPEAT);    // One per cell, repeated
    }
    return texture;
}

// Make the texture a reserved name describes, or a texture with id 0 (a failure) for an unknown name.
static Texture2D GenerateTexture(const char *name)
{
    Texture2D none = {0};
    if (!strncmp(name, "@cell:", 6))
    {
        return GenerateCellLook(name + 6);
    }
    float amount = GRAIN_DEFAULT_AMOUNT;
    if (strncmp(name, "@grain", 6) != 0 || (name[6] != '\0' && (name[6] != ':' || sscanf(name + 7, "%f", &amount) != 1)))
    {
        LOG_ERROR("TextureRegistry: unknown generated texture '%s' (use @grain, @grain:<amount 0..1> or @cell:<look>)",
                  name);
        return none;
    }
    amount = (amount > 1.0f) ? 1.0f : (amount < 0.0f ? 0.0f : amount);

    // A grey speckle image: each texel is white darkened by up to `amount`, the same on every channel.
    Image image = GenImageColor(GRAIN_TEXTURE_SIZE, GRAIN_TEXTURE_SIZE, WHITE);
    Color *pixels = (Color *)image.data;
    for (int y = 0; y < GRAIN_TEXTURE_SIZE; y++)
    {
        for (int x = 0; x < GRAIN_TEXTURE_SIZE; x++)
        {
            unsigned char level = (unsigned char)(255.0f * (1.0f - amount * GrainHash((uint32_t)x, (uint32_t)y)) + 0.5f);
            pixels[y * GRAIN_TEXTURE_SIZE + x] = (Color){level, level, level, 255};
        }
    }
    Texture2D texture = LoadTextureFromImage(image);
    UnloadImage(image);
    if (texture.id != 0)
    {
        SetTextureFilter(texture, TEXTURE_FILTER_POINT); // Crisp grains, not a blur
        SetTextureWrap(texture, TEXTURE_WRAP_REPEAT);    // Tiles seamlessly
    }
    return texture;
}

// ============================================================================
// Lifecycle
// ============================================================================

// Initialise the backing storage once. Idempotent, mirroring InitEntityCatalogue's guard. MUST run
// after the GL context exists; LoadOrGet uploads to the GPU.
void TextureRegistry_Init(void)
{
    if (g_initialised)
    {
        return; // Idempotent: allocate exactly once.
    }

    g_textures = MakeLArray(8, sizeof(TextureRecord));
    g_initialised = true;
}

// The textures once sat directly in resources/ and now live in resources/textures/ (resources/texture_catalogue.h). A
// scene, prefab or tile written before the move still names "resources/<file>": when that file is gone but
// "resources/textures/<file>" exists, the new path is used, and it is the one the registry stores (so a re-save
// writes it). Returns `path` itself, or `out` holding the new path.
static const char *ResolveLegacyTexturePath(const char *path, char *out, size_t out_size)
{
    static const char old_folder[] = "resources/";
    static const char new_folder[] = "resources/textures/";
    if (strncmp(path, old_folder, sizeof old_folder - 1) != 0 || strncmp(path, new_folder, sizeof new_folder - 1) == 0 ||
        FS_FileExists(path))
    {
        return path;
    }
    snprintf(out, out_size, "%s%s", new_folder, path + sizeof old_folder - 1);
    return FS_FileExists(out) ? out : path;
}
// Load-once accessor. Returns the existing id if `path` is already loaded, otherwise loads via
// LoadTexture, stores a new record and returns its id. Returns INVALID_TEXTURE_ID (logged) on a
// NULL/empty path or a load failure.
TextureId TextureRegistry_LoadOrGet(const char *path)
{
    // Reject an unusable path before touching the GPU.
    if (path == NULL || path[0] == '\0')
    {
        LOG_ERROR("TextureRegistry_LoadOrGet: NULL or empty path");
        return INVALID_TEXTURE_ID;
    }

    // Defensive self-init so a mis-ordered caller logs a clear failure rather than touching a NULL
    // array. The designed boot order (TextureRegistry_Init beside EntityRegistry_Init) means this
    // branch is not normally taken.
    if (!g_initialised)
    {
        TextureRegistry_Init();
    }

    char resolved[TEXTURE_REGISTRY_PATH_MAX];
    path = ResolveLegacyTexturePath(path, resolved, sizeof resolved);
    // Load-once: linear scan for a record whose path matches. Linear is correct and simple for the
    // handful of textures here, matching the catalogue's own linear access and avoiding a map.
    for (int i = 0; i < g_textures.count; i++)
    {
        const TextureRecord *record = (const TextureRecord *)LArray_Get(&g_textures, i);
        if (record != NULL && strcmp(record->path, path) == 0)
        {
            return record->id; // Already loaded: return the cached handle, no second GPU upload.
        }
    }

    // First sight of this path: generate it (a reserved "@" name) or upload the file. raylib sets texture.id to 0 on
    // failure.
    Texture2D texture = (path[0] == '@') ? GenerateTexture(path) : LoadTexture(path);
    if (texture.id == 0)
    {
        LOG_ERROR("TextureRegistry_LoadOrGet: failed to load '%s'", path);
        return INVALID_TEXTURE_ID; // Do NOT store or UnloadTexture a zero-id texture.
    }

    // Build a dense 1-based record so 0 stays the sentinel, and copy the path into the fixed buffer
    // (snprintf truncates safely if the path is longer than the buffer).
    TextureRecord record = {0};
    record.id = (TextureId)(g_textures.count + 1);
    record.texture = texture;
    snprintf(record.path, sizeof record.path, "%s", path);
    record.width = texture.width;
    record.height = texture.height;

    LArray_Push(&g_textures, &record);
    return record.id;
}

// Borrowed load path stored for `id`, or NULL for the sentinel / an out-of-range id. The pointer is into the
// registry record and is valid until the registry grows or shuts down: copy it if it must outlive the call.
const char *TextureRegistry_GetPath(TextureId id)
{
    if (id == INVALID_TEXTURE_ID)
    {
        return NULL;
    }

    int index = (int)(id - 1);
    if (index < 0 || index >= g_textures.count)
    {
        return NULL;
    }

    const TextureRecord *record = (const TextureRecord *)LArray_Get(&g_textures, index);
    return record ? record->path : NULL;
}

// Borrowed pointer to the Texture2D for `id`, or NULL for the sentinel / an out-of-range id.
// Graceful-empty, exactly like Catalogue_GetParams.
const Texture2D *TextureRegistry_Get(TextureId id)
{
    if (id == INVALID_TEXTURE_ID)
    {
        return NULL;
    }

    // Ids are dense 1-based indices, so the slot is id - 1; bounds-check before dereferencing.
    int index = (int)(id - 1);
    if (index < 0 || index >= g_textures.count)
    {
        return NULL;
    }

    const TextureRecord *record = (const TextureRecord *)LArray_Get(&g_textures, index);
    return record ? &record->texture : NULL; // Borrowed: caller must not UnloadTexture it.
}

void TextureRegistry_EnableMipmaps(TextureId id)
{
    const int index = (int)id - 1;
    TextureRecord *record = (id != INVALID_TEXTURE_ID && index < g_textures.count)
                                ? (TextureRecord *)LArray_Get(&g_textures, index)
                                : NULL;
    if (!record || record->mipmapped || record->texture.id == 0)
    {
        return;
    }
    // Smaller copies of the texture for when it is drawn small: sampled crisp up close (nearest when magnified), blended
    // between the copies as it shrinks, so a surface tiled with many tiny repeats does not shimmer.
    GenTextureMipmaps(&record->texture);
    rlTextureParameters(record->texture.id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_NEAREST);
    rlTextureParameters(record->texture.id, RL_TEXTURE_MIN_FILTER, RL_TEXTURE_FILTER_MIP_LINEAR);
    record->mipmapped = true;
}

// Release every GPU texture (while the GL context is still open) then dispose the backing array.
// Idempotent. This is the SOLE place UnloadTexture runs, one call per load, honouring the registry's
// sole-owner contract.
void TextureRegistry_Shutdown(void)
{
    if (!g_initialised)
    {
        return;
    }

    // One UnloadTexture per LoadTexture (the GPU analogue of the catalogue's single DisposeLArray).
    for (int i = 0; i < g_textures.count; i++)
    {
        TextureRecord *record = (TextureRecord *)LArray_Get(&g_textures, i);
        if (record != NULL)
        {
            UnloadTexture(record->texture);
        }
    }

    ClearLArray(&g_textures); // Frees the internal buffer; the stack struct remains.
    g_textures = (LArray){0};   // Clear so a later re-init starts from a clean state.
    g_initialised = false;
}
