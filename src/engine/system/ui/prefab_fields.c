/**********************************************************************************************
*
PREFAB FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/prefab_fields.h"
#include <stdio.h>  // snprintf
#include <string.h> // strcmp, strncmp
#include "entities/entity_catalogue.h" // PREFAB_DIR, Catalogue_MakePrefabId / Reload / FindId
#include "entities/entity_prefab.h"    // EntityPrefab_SaveEntity
#include "filesystem/filesystem.h"     // FS_FileExists
#include "persistence/scene_body_prefab.h" // SceneBodyPrefab_Save
#include "persistence/scene_io.h"      // SceneIO_SetStatus
#include "system/ui/confirm_dialog.h"
#include "system/ui/panel_shared.h"    // PanelShared_PrimaryOfKind / ResolveEntityRef
#include "system/ui_system.h"          // UIState_SetActivePrefab
#include "world/universe.h"
#include "world/world3d.h"             // World3d_BodyOfId
// Longest path kept for a pending overwrite.
#define PREFAB_PATH_MAX 512
// The name typed in the card (panel state, kept across selections).
static char s_name[CATALOGUE_PREFAB_ID_MAX] = "";
// The save waiting for the overwrite confirmation (the dialog copies its strings; the callback reads this).
static struct
{
    EntityId object;                         // The object to save (re-resolved when confirmed)
    char     prefab_id[CATALOGUE_PREFAB_ID_MAX];
    char     path[PREFAB_PATH_MAX];
} s_pending;
// Read the name field.
static BindingValue PrefabFields_Query(int key)
{
    (void)key;
    return (BindingValue){.type = BIND_STRING, .as.s = s_name};
}
// Store the typed name. Nothing in the scene changes, so there is no undo step.
static bool PrefabFields_Write(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_STRING || !value.as.s || strlen(value.as.s) >= sizeof s_name)
    {
        return false; // The field reverts
    }
    snprintf(s_name, sizeof s_name, "%s", value.as.s);
    return true;
}
UIBinding PrefabFields_ResolveBinding(const char *binding_string)
{
    if (binding_string && !strcmp(binding_string, "sm.prefab.name"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = PrefabFields_Query,
            .query_key = 0,
            .value_type = BIND_STRING,
            .write = PrefabFields_Write,
            .write_key = 0,
        };
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
// Write the prefab file for `object` and, when that works, reload the catalogue and select the new prefab. Reports the
// result on the status line. A 3D body is written by the scene codec, a 2D entity by the entity prefab writer.
static bool WritePrefab(EntityId object, const char *prefab_id, const char *path)
{
    char status[128];
    bool ok = false;
    if (World3d_BodyOfId(object, NULL))
    {
        ok = SceneBodyPrefab_Save(object, prefab_id, path);
    }
    else
    {
        const Newtonoid2d *entity = Universe_GetEntityByID(&G_Universe, object, NULL);
        if (!entity)
        {
            SceneIO_SetStatus("Prefab not saved: nothing selected");
            return false;
        }
        ok = EntityPrefab_SaveEntity(entity, prefab_id, path);
        if (!ok)
        {
            SceneIO_SetStatus("Prefab not saved: portal, rotor and gear entities cannot be prefabs");
            return false;
        }
    }
    if (!ok)
    {
        snprintf(status, sizeof status, "Prefab not saved: cannot write %s", prefab_id);
        SceneIO_SetStatus(status);
        return false;
    }
    // List the new file and choose it for the spawn tool (found again by id: indices change on reload).
    Catalogue_Reload();
    const int index = Catalogue_FindId(prefab_id);
    if (index >= 0)
    {
        UIState_SetActivePrefab(index);
    }
    snprintf(status, sizeof status, "Saved prefab %s", prefab_id);
    SceneIO_SetStatus(status);
    return true;
}
// Result of the overwrite confirmation: write only when accepted.
static void OnOverwriteResult(bool confirmed, void *user_data)
{
    (void)user_data;
    if (confirmed)
    {
        WritePrefab(s_pending.object, s_pending.prefab_id, s_pending.path);
    }
}
bool PrefabFields_SaveSelected(void)
{
#if defined(PLATFORM_WEB)
    SceneIO_SetStatus("Not available on Web");
    return false;
#else
    TargetRef ref;
    if (!PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref))
    {
        SceneIO_SetStatus("Prefab not saved: select a 3D body or an entity");
        return false;
    }
    const EntityId object = ref.as.entity;
    const bool is_body = World3d_BodyOfId(object, NULL) != NULL;
    // The id (with its 2d_ / 3d_ prefix) and the file it names.
    char prefab_id[CATALOGUE_PREFAB_ID_MAX];
    if (!Catalogue_MakePrefabId(s_name, is_body, prefab_id, sizeof prefab_id))
    {
        SceneIO_SetStatus("Prefab not saved: enter a name");
        return false;
    }
    char path[PREFAB_PATH_MAX];
    if (snprintf(path, sizeof path, "%s%s.json", PREFAB_DIR, prefab_id) >= (int)sizeof path)
    {
        SceneIO_SetStatus("Prefab not saved: path too long");
        return false;
    }
    // A 2D entity that cannot be a plain polygon prefab is refused before any prompt.
    if (!is_body)
    {
        const Newtonoid2d *entity = PanelShared_ResolveEntityRef(ref);
        if (!entity || !EntityPrefab_IsSavable(entity))
        {
            SceneIO_SetStatus("Prefab not saved: portal, rotor and gear entities cannot be prefabs");
            return false;
        }
    }
    if (!FS_FileExists(path))
    {
        return WritePrefab(object, prefab_id, path);
    }
    // The prefab exists: ask first, and write only if confirmed.
    s_pending.object = object;
    snprintf(s_pending.prefab_id, sizeof s_pending.prefab_id, "%s", prefab_id);
    snprintf(s_pending.path, sizeof s_pending.path, "%s", path);
    char message[CONFIRM_DIALOG_MESSAGE_MAX];
    snprintf(message, sizeof message, "A prefab named %s already exists. Replace it?", prefab_id);
    ConfirmDialogDesc prompt = {
        .title = "Overwrite prefab",
        .message = message,
        .confirm_label = "OVERWRITE",
        .cancel_label = "CANCEL",
        .confirm_role = UI_ROLE_DANGER,
        .on_result = OnOverwriteResult,
    };
    return ConfirmDialog_Open(&prompt);
#endif
}
