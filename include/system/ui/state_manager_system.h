#ifndef STATE_MANAGER_SYSTEM_H
#define STATE_MANAGER_SYSTEM_H

#include "system/view_host_system.h"
#include "camera/camera.h"
#include "ui/ui.h"

void InitStateManagerSystem(void);
// Destroy the state-manager panel and clear its cached UI references.
void DestroyStateManagerSystem(void);
void DrawStateManagerSystem(void);
UIElement *GetStateManagerRoot(void);
void MarkStateManagerRefreshDirty(void);
void UpdateStateManagerSelectedBody2d(void);
// True while the Entity Manager shows its COLLIDER tab (the pieces an entity or body collides as): the transform tool
// and the geometry editor then work on the chosen piece instead of the whole object or its outline.
bool StateManager_IsColliderViewActive(void);
// Write the panel's header, sub-line, active tab and chosen piece as one text line (the UI-state log hotkey).
void StateManager_DescribeUiState(char *out, size_t bytes);

// Debug-basis hooks for the panel's coordinate space (used by the diagnostics basis editor).
Frame2d *GetStateManagerSpaceFrame(void);
bool SetStateManagerSpaceBasis(Vector2d basis_u, Vector2d basis_v);
void ResetStateManagerSpaceBasis(void);

#endif
