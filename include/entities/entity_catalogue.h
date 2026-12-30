/**********************************************************************************************
*
ENTITY CATALOGUE MODULE
*
A data-driven catalogue of spawnable prefabs. At boot the module enumerates the prefab .json files (prefabs/) once and
parses each into a flat array of {prefab id, creation params or body record} entries. It is the single source of truth
for "which prefabs can be spawned": the active-prefab selecter clamps against Catalogue_Count(), the spawn tool places
the active entry, and the detail strip reports it.
*
Every prefab is made for one kind of world, and its id says which: "2d_*" is an entity prefab (a 2D body, for 2D
worlds) and "3d_*" a body prefab (a 3D body record, for 3D worlds). A file whose prefix does not match what it holds,
or that has neither prefix, is refused with a logged reason, so the name never misleads. Nothing converts a prefab from
one kind to the other when it is spawned.
*
**********************************************************************************************/
#ifndef ENTITY_CATALOGUE_H
#define ENTITY_CATALOGUE_H

#include "entities/entity_factory.h" // EntityCreateParams
#include "cJSON.h"                   // A body prefab keeps its body record
#include "world/world_kind.h"        // WorldKind (the kind of world a prefab is made for)

// Maximum stored length of a prefab id (fixed buffer; no heap string) so a catalogue entry stays
// shallow-dispose. 64 comfortably holds the authored ids ("2d_gear", "2d_portal", ...) with room
// to spare.
#define CATALOGUE_PREFAB_ID_MAX 64

// The folder prefabs are read from. Debug builds use the source tree (PREFAB_SOURCE_DIR, set by CMake) so a saved
// prefab survives the build copying src/engine/prefabs beside the executable; other builds use that copy.
#if defined(PREFAB_SOURCE_DIR)
#define PREFAB_DIR PREFAB_SOURCE_DIR
#else
#define PREFAB_DIR "prefabs/"
#endif
// One catalogue entry: the prefab's id (fixed buffer) plus its fully-parsed creation params. A 2D prefab owns no heap
// buffer (EntityCreateParams embeds an LArray, but the prefab loader leaves it NULL). A body prefab (a 3D body, see
// persistence/scene_body_prefab.h) has zeroed params and owns its `body` record, which dispose deletes.
typedef struct CatalogueEntry
{
    char               prefab_id[CATALOGUE_PREFAB_ID_MAX];
    EntityCreateParams params;
    cJSON             *body; // The body record of a body prefab; NULL for a 2D prefab
} CatalogueEntry;

// Enumerate prefabs/*.json ONCE and load each into the catalogue. Idempotent: a second call is a
// no-op while the catalogue is already populated. Safe to call before any consumer reads the count.
void InitEntityCatalogue(void);

// Release the catalogue's backing storage and every body prefab's record. Idempotent.
void DisposeEntityCatalogue(void);

// Number of prefabs in the catalogue (0 if none were found). Single source of truth for the
// active-prefab clamp/wrap, exactly as TilePalette_TypeCount() is for the active tile type.
int Catalogue_Count(void);

// Prefab id for entry i, or "" when i is out of range. Borrowed pointer into catalogue storage;
// valid until DisposeEntityCatalogue. Never NULL.
const char *Catalogue_GetId(int i);

// Creation params for entry i, or NULL when i is out of range or the catalogue is empty. Borrowed
// pointer into catalogue storage; the caller COPIES it (e.g. to set anchor_position) before spawn.
const EntityCreateParams *Catalogue_GetParams(int i);

// Body record of entry i (a 3D body prefab), or NULL for a 2D prefab or an out-of-range i. Borrowed pointer into
// catalogue storage; valid until DisposeEntityCatalogue.
const cJSON *Catalogue_GetBody(int i);
// Index of the entry whose prefab id is `prefab_id`, or -1 when there is none.
int Catalogue_FindId(const char *prefab_id);
// The kind of world entry i is made for: WORLD_KIND_3D for a body prefab (a 3D body), WORLD_KIND_2D for an entity prefab
// (a 2D body). The id's prefix always agrees (InitEntityCatalogue refuses a file whose prefix does not).
WorldKind Catalogue_GetWorldKind(int i);
// The id prefix of the prefabs made for `kind`: "2d_" or "3d_" (Catalogue_MakePrefabId adds it).
const char *Catalogue_PrefixOf(WorldKind kind);

// Turn a name typed by the user into a prefab id: lower-case, spaces become '_', only a-z 0-9 '_' '-' kept, at most 48
// characters, and the automatic prefix "3d_" (`is_body`) or "2d_" in front. A typed prefix
// equal to the automatic one is not doubled. Returns false (out is ""), when nothing is left of the name.
bool Catalogue_MakePrefabId(const char *typed, bool is_body, char *out, size_t out_size);
// Read the prefab folder again (dispose, then init), so a newly saved prefab is listed. Entry indices may change:
// find an entry again by id (Catalogue_FindId).
void Catalogue_Reload(void);
#endif // ENTITY_CATALOGUE_H
