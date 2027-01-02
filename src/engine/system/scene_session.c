// Application side of the scene save and load code: registers the SceneHost hooks and owns the load confirmation
// dialog, so persistence never includes the UI or system layers.
#include <stdio.h>
#include "persistence/scene_host.h"
#include "persistence/scene_io.h"
#include "system/scene_session.h"
#include "system/systems.h"
#include "system/ui/confirm_dialog.h"
#include "system/ui/popup_menu.h"
#include "system/ui/state_manager_system.h"
#include "system/ui_system.h"
#include "system/universe_system.h"
#include "world/universe.h"
// Hook: the drag state lives in the world system.
static bool SceneSession_DragActive(void)
{
    return WorldSystem_IsDragActive();
}
// Hook: drops everything that holds ids or pointers into the old scene (the scene itself is reset by the loader).
static void SceneSession_ResetTransient(void)
{
    // Pointer-bearing drag snapshots are cleared WITHOUT restoring (restoring would wake bodies through stale pointers).
    WorldSystem_ResetTransientState();
    Universe_ResetTransientInput();
    // Selection holds entity ids and cell pointers; clear the set and the single-valued mirrors.
    UIState_SetSelection(NULL, NULL, -1);
    SelectionSet_Clear();
    UIState_SyncPrimaryFieldsFromSet();
    HidePopupMenu();
    MarkStateManagerRefreshDirty();
}
// Registers the hooks persistence needs. Call once at start-up.
void SceneSession_Init(void)
{
    SceneHost host = {
        .get_camera = UniverseSystem_GetCameraState,
        .set_camera = UniverseSystem_SetCameraState,
        .drag_active = SceneSession_DragActive,
        .reset_transient = SceneSession_ResetTransient,
    };
    SceneIO_SetHost(&host);
}
// Slot the open load prompt will load. The dialog copies its strings but only hands back a pointer, so the slot name
// lives here (static storage); only one prompt can be open at a time.
static char s_prompt_slot[SCENE_SLOT_NAME_MAX] = SCENE_QUICK_SLOT;
// Result of the load confirmation dialog: LOAD queues the real load (still performed at the safe service point);
// CANCEL does nothing, leaving the scene untouched.
static void SceneSession_OnLoadPromptResult(bool confirmed, void *user_data)
{
    if (confirmed)
    {
        SceneIO_RequestLoad((const char *)user_data);
    }
}
// Ask before loading slot `slot_name`. SceneIO_CanLoad reports a refusal in the status text without opening anything;
// otherwise the confirmation dialog opens (loading discards unsaved changes, so its confirm button is DANGER). Only
// the dialog's LOAD button queues the load.
void ScenePrompt_Load(const char *slot_name)
{
    if (!SceneIO_CanLoad(slot_name, s_prompt_slot, sizeof s_prompt_slot))
    {
        return;
    }
    static char message[SCENE_SLOT_NAME_MAX + 80]; // The dialog copies its strings; one prompt is open at a time
    snprintf(message, sizeof message, "Replace the current scene with the save '%s'? Unsaved changes will be lost.",
             s_prompt_slot);
    ConfirmDialogDesc prompt = {
        .title = "Load scene",
        .message = message,
        .confirm_label = "LOAD",
        .cancel_label = "CANCEL",
        .confirm_role = UI_ROLE_DANGER,
        .on_result = SceneSession_OnLoadPromptResult,
        .user_data = s_prompt_slot,
    };
    // Refused only when another dialog is already open; nothing to report then (the user is answering it).
    ConfirmDialog_Open(&prompt);
}