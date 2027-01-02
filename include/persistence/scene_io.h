/**********************************************************************************************
*
SCENE IO MODULE
*
Saves and loads the whole game scene (universe camera, worlds, cells and
entities) as a JSON v1 file. Requests are queued by hotkeys or commands and serviced at one
safe point per frame (SceneIO_Service, called right after ProcessCommandQueue).
*
**********************************************************************************************/
#ifndef SCENE_IO_H
#define SCENE_IO_H

#include <stdbool.h>

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define SCENE_SCHEMA_MIN 1           // Oldest version this build can load (older files go through scene_migrations.c).
#define SCENE_SCHEMA_CURRENT 6       // Version written by this build; a newer file is refused. 2: "engine" per world. 3: the sun is a world component ("sun"). 4: a 3D body's sleep key is "sleeping", as an entity's. 5: the role "newtonoid" is written "body"; the old name is still read (alias in entities/entity_flag_names.c), so no migration step is needed. 6: spin is a "motor" component; the 5 -> 6 step turns a driver gear's is_driver / drive_angular_velocity and an auto-spinning rotor's auto_spin / spin_rate into one.
#define SCENE_QUICK_SLOT "quicksave" // The first slot (saves/quicksave.json) the hotkeys and toolbar buttons use, until another is saved or loaded
#define SCENE_SLOT_NAME_MAX 48       // Bytes of a slot name, its terminator included
#define SCENE_MAX_SLOTS 32           // Saves SceneIO_ListSlots lists at most (the newest)
#define SCENE_MAX_ENTITIES 30000     // Hard cap on saved entities (ids are limited to about 32.7k in total).

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef struct SceneIOResult
{
    bool ok;           // True when the whole operation succeeded.
    int warnings;      // Recoverable problems (non-finite numbers, unknown tile names ...).
    char message[160]; // Short human-readable outcome (also shown in the status text).
} SceneIOResult;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

// Queue a save / load of slot `slot_name` (letters, digits, '_' and '-' only; NULL means the quick slot).
// Nothing happens until the next SceneIO_Service call.
void SceneIO_RequestSave(const char *slot_name);
void SceneIO_RequestLoad(const char *slot_name);

// Queue a load of the most recently written save file (newest saves/*.json), without confirmation: the start-up load.
// Returns false, queuing nothing, when there is no save (or on Web).
bool SceneIO_RequestLoadLatest(void);
// The slot last saved or loaded (SCENE_QUICK_SLOT until then): the one Ctrl+S, Ctrl+O and the toolbar's buttons use.
const char *SceneIO_CurrentSlot(void);
// The saves in saves/ that can be loaded by name, newest first: up to `capacity` slot names into `out_names`. Returns
// how many (0 on Web).
int SceneIO_ListSlots(char out_names[][SCENE_SLOT_NAME_MAX], int capacity);

// Whether slot `slot_name` can be loaded now: false with the status text set ("No such save", "Release the mouse
// first", ...) when not. On success copies the checked slot name into `out_slot`. The confirmation dialog
// (ScenePrompt_Load in system/scene_session.h) asks this first; the Ctrl+Alt+R self-check bypasses both.
bool SceneIO_CanLoad(const char *slot_name, char *out_slot, size_t out_size);

// Queue the Ctrl+Alt+R round-trip self-check (save to memory, load it, save again, compare). Debug aid; the scene
// is left equivalent to how it was.
void SceneIO_RequestSelfCheck(void);

// Service point: runs any queued request. Call once per frame, after ProcessCommandQueue and before the
// worlds update, so no world is mid-update while the scene is read.
void SceneIO_Service(void);

// Write the current scene to `path` (via "<path>.tmp", flushed to disk, then an OS-level replace that keeps "<path>.bak"; a failure leaves the old save intact).
SceneIOResult SceneIO_SaveFile(const char *path);
// Load a scene file, replacing the live scene (scene_load.c). A file that fails validation leaves the scene
// untouched; a load that fails after the old scene was released is rolled back to an in-memory snapshot.
// Sleeping entities stay asleep: the sleep records are re-seeded from the file.
SceneIOResult SceneIO_LoadFile(const char *path);

// Latest status line ("Saved 212 entities ..."), or "" when none. Writes the seconds since it was set to *age_seconds
// (may be NULL).
const char *SceneIO_StatusText(float *age_seconds);
// Replace that status line (also used by undo and redo for their messages).
void SceneIO_SetStatus(const char *text);

#endif
