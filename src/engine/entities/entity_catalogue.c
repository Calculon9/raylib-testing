/**********************************************************************************************
*
ENTITY CATALOGUE MODULE (implementation)
*
Enumerates the prefab folder (PREFAB_DIR) once at boot and parses each *.json into a flat LArray of
CatalogueEntry value structs. Storage is a single file-local LArray with a heap internal buffer.
A 2D prefab's EntityCreateParams owns no heap buffer (the prefab loader zero-initialises
physics.surface and never fills surface.surface_vectors), but a body prefab owns its cJSON body
record, so disposal deletes each entry's body and then clears the array once. The accessors degrade gracefully (empty catalogue
=> count 0, id "", params NULL) so a missing init never crashes a consumer.
*
**********************************************************************************************/
#include "entities/entity_catalogue.h"

#include <stdbool.h>
#include <stdio.h> // snprintf

#include "filesystem/filesystem.h" // FS_ListDirectoryFiles / FS_FreeFileList / FS_FileStem
#include <ctype.h> // tolower
#include <string.h> // strcmp, strncmp
#include "entities/entity_prefab.h" // EntityPrefab_LoadAny
#include "collections/linear_array.h" // LArray and its API
#include "common/common.h" // LOG_ERROR

// ============================================================================
// Catalogue storage (module-owned)
// ============================================================================

// Flat array of CatalogueEntry value structs. Backed by a single heap buffer (the LArray's
// items block); a body prefab's record is owned by its entry and deleted on dispose.
static LArray g_catalogue = {0};
// Guards the one-shot enumeration (InitEntityCatalogue) and the one-shot dispose.
static bool g_initialised = false;

// ============================================================================
// Lifecycle
// ============================================================================

// Enumerate PREFAB_DIR/*.json once and parse each (2D or body prefab) into a flat catalogue entry.
// A prefab that fails to parse is
// logged and skipped so one bad file does not sink the rest of the catalogue.
void InitEntityCatalogue(void)
{
    if (g_initialised)
    {
        return; // Idempotent: load exactly once.
    }

    g_catalogue = MakeLArray(8, sizeof(CatalogueEntry));

    // Custom enumeration: non-recursive, filtered to .json. The returned list is heap-owned and
    // released with FS_FreeFileList inside this function.
    FS_FileList files = FS_ListDirectoryFiles(PREFAB_DIR, ".json");
    for (int i = 0; i < files.count; i++)
    {
        CatalogueEntry entry = {0};
        if (!EntityPrefab_LoadAny(files.paths[i], &entry.params, &entry.body))
        {
            // Skip a malformed prefab; keep the remainder of the catalogue usable.
            LOG_ERROR("InitEntityCatalogue: failed to parse prefab '%s'; skipping", files.paths[i]);
            continue;
        }

        // Derive the id from the file stem (e.g. 2d_gear.json -> "2d_gear"), written straight into
        // the fixed buffer so the entry retains no pointer into the owned path list. The stem
        // equals the authored prefab_id in the existing files; the loader does not return the
        // JSON id.
        FS_FileStem(files.paths[i], entry.prefab_id, sizeof(entry.prefab_id));
        // The prefix must name what the file holds: a body record is a 3D prefab, anything else a 2D one.
        const char *prefix = Catalogue_PrefixOf(entry.body ? WORLD_KIND_3D : WORLD_KIND_2D);
        if (strncmp(entry.prefab_id, prefix, strlen(prefix)) != 0)
        {
            LOG_ERROR("InitEntityCatalogue: '%s' holds a %s but its name does not start with '%s'; skipping\n",
                      files.paths[i], entry.body ? "3D body record" : "2D entity", prefix);
            cJSON_Delete(entry.body);
            continue;
        }

        LArray_Push(&g_catalogue, &entry);
    }
    FS_FreeFileList(&files); // Release the path list immediately (nothing retained from it).

    g_initialised = true;
    LOG_INFO("InitEntityCatalogue: %d prefabs loaded from %s\n", LArray_Count(&g_catalogue), PREFAB_DIR);
}

// Release the catalogue's backing storage and every body prefab's record. Idempotent: a second call is a no-op.
void DisposeEntityCatalogue(void)
{
    if (!g_initialised)
    {
        return;
    }
    // A body prefab owns its record; a 2D prefab's body is NULL (cJSON_Delete accepts NULL).
    for (int i = 0; i < LArray_Count(&g_catalogue); i++)
    {
        cJSON_Delete(((CatalogueEntry *)LArray_Get(&g_catalogue, i))->body);
    }
    // g_catalogue is a file-local VALUE struct (made with MakeLArray), not a heap-allocated
    // LArray from AllocLArray. DisposeLArray() frees the internal buffer AND free()s the LArray
    // struct pointer itself - which here is &g_catalogue, a static address, so that free() is
    // undefined behaviour and segfaults on shutdown. ClearLArray() releases only the internal
    // buffer and leaves the struct intact, matching how every other value/embedded LArray in the
    // engine is torn down (see world.c, ui_system.c, view_host_system.c).
    ClearLArray(&g_catalogue);   // Frees the internal buffer; the static struct remains.
    g_catalogue = (LArray){0};   // Clear so a later re-init starts from a clean state.
    g_initialised = false;
}

// ============================================================================
// Accessors
// ============================================================================

// Number of prefabs in the catalogue (0 when empty or not yet initialised).
int Catalogue_Count(void)
{
    return LArray_Count(&g_catalogue);
}

// Prefab id for entry i, or "" when i is out of range. Never NULL.
const char *Catalogue_GetId(int i)
{
    if (i < 0 || i >= Catalogue_Count())
    {
        return "";
    }
    const CatalogueEntry *entry = (const CatalogueEntry *)LArray_Get(&g_catalogue, i);
    return entry ? entry->prefab_id : "";
}

// Creation params for entry i, or NULL when i is out of range or the catalogue is empty. Borrowed
// pointer into catalogue storage; the caller copies it before spawn.
const EntityCreateParams *Catalogue_GetParams(int i)
{
    if (i < 0 || i >= Catalogue_Count())
    {
        return NULL;
    }
    const CatalogueEntry *entry = (const CatalogueEntry *)LArray_Get(&g_catalogue, i);
    return entry ? &entry->params : NULL;
}
// Body record of entry i, or NULL when the entry is a 2D prefab or i is out of range.
const cJSON *Catalogue_GetBody(int i)
{
    if (i < 0 || i >= Catalogue_Count())
    {
        return NULL;
    }
    const CatalogueEntry *entry = (const CatalogueEntry *)LArray_Get(&g_catalogue, i);
    return entry ? entry->body : NULL;
}
// Longest typed name kept by Catalogue_MakePrefabId (the prefix is added on top; the id still
// fits CATALOGUE_PREFAB_ID_MAX).
#define CATALOGUE_NAME_MAX 48
// Re-enumerate the prefab folder: release everything, then load it again.
void Catalogue_Reload(void)
{
    DisposeEntityCatalogue();
    InitEntityCatalogue();
}
// Build a prefab id from typed text (rules in the header).
bool Catalogue_MakePrefabId(const char *typed, bool is_body, char *out, size_t out_size)
{
    if (!out || out_size == 0)
    {
        return false;
    }
    out[0] = '\0';
    const char *prefix = Catalogue_PrefixOf(is_body ? WORLD_KIND_3D : WORLD_KIND_2D);
    const size_t prefix_length = strlen(prefix);
    // Clean the name into a local buffer first: lower-case, spaces to '_', other characters dropped.
    char name[CATALOGUE_PREFAB_ID_MAX];
    size_t length = 0;
    for (const char *c = typed; c && *c && length < CATALOGUE_NAME_MAX; c++)
    {
        char ch = (char)tolower((unsigned char)*c);
        if (ch == ' ')
        {
            ch = '_';
        }
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
        {
            name[length++] = ch;
        }
    }
    name[length] = '\0';
    // A typed leading prefix equal to the automatic one is not doubled.
    const char *base = name;
    if (strncmp(name, prefix, prefix_length) == 0)
    {
        base += prefix_length;
    }
    if (base[0] == '\0')
    {
        return false;
    }
    // The prefix plus the name must fit the id buffer (and the caller's).
    const size_t capacity = out_size < CATALOGUE_PREFAB_ID_MAX ? out_size : CATALOGUE_PREFAB_ID_MAX;
    const int written = snprintf(out, capacity, "%s%s", prefix, base);
    return written > 0 && (size_t)written < capacity;
}
// The kind of world entry i is made for (a body record is a 3D body; an out-of-range i reads as 2D).
WorldKind Catalogue_GetWorldKind(int i)
{
    return Catalogue_GetBody(i) ? WORLD_KIND_3D : WORLD_KIND_2D;
}
// The id prefix of the prefabs made for a kind of world.
const char *Catalogue_PrefixOf(WorldKind kind)
{
    return kind == WORLD_KIND_3D ? "3d_" : "2d_";
}
// Index of the entry with this prefab id, or -1.
int Catalogue_FindId(const char *prefab_id)
{
    for (int i = 0; prefab_id && i < Catalogue_Count(); i++)
    {
        if (strcmp(Catalogue_GetId(i), prefab_id) == 0)
        {
            return i;
        }
    }
    return -1;
}
