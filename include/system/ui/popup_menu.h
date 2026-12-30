/**********************************************************************************************
*
POPUP MENU MODULE
*
**********************************************************************************************/
#ifndef POPUP_MENU_H
#define POPUP_MENU_H

#include "math/cvectors2d.h"
#include "entities/entity_id.h" // EntityId (the world the create items make their body in)
#include "system/view_host_system.h"
#include "ui/ui.h"

void InitPopupMenu(void);
// Destroy the popup panel and clear its cached UI references.
void DestroyPopupMenu(void);
// Open the menu at `position` (root-world coordinates, where it is drawn). Its create items make their body in the world
// `spawn_world_id` at `spawn_point` (that world's own frame): the world under the pointer when the menu opened.
void ShowPopupMenu(Vector2d position, EntityId spawn_world_id, Vector2d spawn_point);
void HidePopupMenu(void);
bool IsPopupMenuVisible(void);
void DrawPopupMenu(void);

UIElement *GetPopupMenuRoot(void);

#endif
