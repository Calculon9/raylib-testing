/**********************************************************************************************
*
PREFAB FIELDS MODULE
*
The "Prefab" card of the Entity Manager PHYS view (state_manager.xml, card "prefab_card"): a name field bound as
"sm.prefab.name" and the SAVE AS PREFAB button. Saving writes the selected object to the prefab folder (PREFAB_DIR) as
3d_<name>.json (a 3D body, through the scene codec: scene_body_prefab.h) or 2d_<name>.json (a 2D entity: its footprint
and extrusion, entity_prefab.h), asks before replacing a prefab of the same id (ConfirmDialog), reloads the catalogue
and selects the new prefab for the spawn tool. The result is reported on the status line (SceneIO_SetStatus). The name
is panel state, not part of any object, so typing it is not an undo step, and neither is a save (it writes a file, not
the scene).
*
**********************************************************************************************/
#ifndef PREFAB_FIELDS_H
#define PREFAB_FIELDS_H
#include <stdbool.h>
#include "system/ui/ui_loader.h" // UIBinding
// Resolve "sm.prefab.name" (the text typed for the next save). Any other name is UI_BIND_SRC_NONE.
UIBinding PrefabFields_ResolveBinding(const char *binding_string);
// Save the primary selected object (a 3D body or a 2D entity) as a prefab named by the field. Refuses with a status
// message, saving nothing, for an empty name, no selection, a portal / rotor / gear entity, or on Web. When the prefab
// id already exists a confirmation opens first and the save happens only if it is accepted. True when a file was
// written or a confirmation was opened.
bool PrefabFields_SaveSelected(void);
#endif // PREFAB_FIELDS_H