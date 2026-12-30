/**********************************************************************************************
 *
 * MESH CACHE MODULE (implementation)
 *
 * One entry per key: the mesh, the copy of the source it was built from and the frame it was last asked for. Entries are
 * found through an open-addressing table (power-of-two size, linear probing, grown when half full). They are never removed
 * one by one: every MESH_CACHE_SWEEP_FRAMES frames the stale ones are freed and the table is rebuilt from the rest. See
 * world/mesh_cache.h.
 *
 **********************************************************************************************/
#include "world/mesh_cache.h"
#include <string.h>
#include "memory/cmemory.h"
#define MESH_CACHE_KEEP_FRAMES 180  // A mesh not asked for in this many frames is freed
#define MESH_CACHE_SWEEP_FRAMES 60  // How often stale meshes are looked for
#define MESH_CACHE_MIN_CAPACITY 64
typedef struct MeshCacheEntry
{
    uint64_t key;             // 0 = unused slot
    Gfx3dMesh *mesh;
    void *source;             // What the mesh was built from (a copy)
    size_t source_bytes;
    unsigned int last_frame;  // The frame it was last asked for
} MeshCacheEntry;
static MeshCacheEntry *s_entries = NULL;
static int s_capacity = 0;
static int s_count = 0;
static unsigned int s_frame = 0;
uint64_t MeshCache_Key(MeshKind kind, uint32_t id, uint32_t sub)
{
    return ((uint64_t)kind << 56) | ((uint64_t)id << 16) | (uint64_t)(sub & 0xFFFFu);
}
// Hash of a key to a table slot (a multiplicative mix; the ids are small dense slot handles).
static int SlotOf(uint64_t key, int capacity)
{
    return (int)(((key * 0x9E3779B97F4A7C15ull) >> 32) & (uint64_t)(capacity - 1));
}
// Insert `entry` (a copy) into a table of `capacity` slots that has room. Returns the slot.
static MeshCacheEntry *InsertInto(MeshCacheEntry *table, int capacity, const MeshCacheEntry *entry)
{
    int slot = SlotOf(entry->key, capacity);
    while (table[slot].key != 0)
    {
        slot = (slot + 1) & (capacity - 1);
    }
    table[slot] = *entry;
    return &table[slot];
}
static void FreeEntry(MeshCacheEntry *entry)
{
    Gfx3dMesh_Destroy(entry->mesh);
    Deallocate(&entry->source, entry->source_bytes);
}
// Replace the table by one of `capacity` slots holding the entries to keep. `drop_stale` frees the entries not asked for in
// MESH_CACHE_KEEP_FRAMES and leaves them out; false keeps every entry (a growth). False when out of memory (nothing changed).
static bool Rebuild(int capacity, bool drop_stale)
{
    MeshCacheEntry *fresh = (MeshCacheEntry *)TryAllocateBytes(sizeof(MeshCacheEntry) * (size_t)capacity);
    if (!fresh)
    {
        return false;
    }
    int kept = 0;
    for (int i = 0; i < s_capacity; i++)
    {
        MeshCacheEntry *entry = &s_entries[i];
        if (entry->key == 0)
        {
            continue;
        }
        if (drop_stale && s_frame - entry->last_frame > MESH_CACHE_KEEP_FRAMES)
        {
            FreeEntry(entry);
            continue;
        }
        InsertInto(fresh, capacity, entry);
        kept++;
    }
    Deallocate((void **)&s_entries, sizeof(MeshCacheEntry) * (size_t)s_capacity);
    s_entries = fresh;
    s_capacity = capacity;
    s_count = kept;
    return true;
}
// The entry of `key`, made (with an empty mesh) when there is none; `*out_new` says which. NULL when out of memory.
static MeshCacheEntry *Acquire(uint64_t key, bool *out_new)
{
    *out_new = false;
    if (s_capacity == 0 && !Rebuild(MESH_CACHE_MIN_CAPACITY, false))
    {
        return NULL;
    }
    int slot = SlotOf(key, s_capacity);
    while (s_entries[slot].key != 0)
    {
        if (s_entries[slot].key == key)
        {
            return &s_entries[slot];
        }
        slot = (slot + 1) & (s_capacity - 1);
    }
    if ((s_count + 1) * 2 > s_capacity && !Rebuild(s_capacity * 2, false))
    {
        return NULL;
    }
    MeshCacheEntry fresh = {.key = key, .mesh = Gfx3dMesh_Create()};
    if (!fresh.mesh)
    {
        return NULL;
    }
    s_count++;
    *out_new = true;
    return InsertInto(s_entries, s_capacity, &fresh);
}
Gfx3dMesh *MeshCache_Acquire(uint64_t key, const void *source, size_t source_bytes, bool *out_stale)
{
    bool is_new = false;
    MeshCacheEntry *entry = key != 0 ? Acquire(key, &is_new) : NULL;
    if (!entry)
    {
        *out_stale = false;
        return NULL;
    }
    entry->last_frame = s_frame;
    *out_stale = is_new || entry->source_bytes != source_bytes || memcmp(entry->source, source, source_bytes) != 0;
    if (*out_stale && entry->source_bytes != source_bytes)
    {
        Deallocate(&entry->source, entry->source_bytes);
        entry->source = TryAllocateBytes(source_bytes);
        entry->source_bytes = entry->source ? source_bytes : 0;
    }
    if (*out_stale && entry->source)
    {
        memcpy(entry->source, source, source_bytes);
    }
    return entry->mesh;
}
void MeshCache_NextFrame(void)
{
    s_frame++;
    if (s_frame % MESH_CACHE_SWEEP_FRAMES == 0 && s_capacity > 0)
    {
        Rebuild(s_capacity, true); // A failure keeps the old table, to be tried again at the next sweep
    }
}
void MeshCache_Shutdown(void)
{
    for (int i = 0; i < s_capacity; i++)
    {
        if (s_entries[i].key != 0)
        {
            FreeEntry(&s_entries[i]);
        }
    }
    Deallocate((void **)&s_entries, sizeof(MeshCacheEntry) * (size_t)s_capacity);
    s_capacity = 0;
    s_count = 0;
}
