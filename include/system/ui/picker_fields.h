/* PICKER FIELDS MODULE: the dropdown buttons on the State Manager cards that choose a substance or matter preset, a fluid,
   a texture or a piece's material by name. Each picker writes through the card's own writer, so a pick is checked as a
   typed value would be. */
#ifndef PICKER_FIELDS_H
#define PICKER_FIELDS_H
#include "system/view_host_system.h" // ViewHostSystem
#include "ui/ui.h"                      // UIElement
// Find the picker buttons under `root`, wire their clicks and mark them as dropdowns; `host` is the panel the lists open inside.
void PickerFields_Register(UIElement *root, ViewHostSystem *host);
// Show each picker's current name on its button (written only when it changes). Call on every panel refresh.
void PickerFields_Refresh(void);
// The piece-material picker's button (the COLLIDER card enables it only for a matter piece), or NULL.
UIElement *PickerFields_PieceMaterialButton(void);
#endif // PICKER_FIELDS_H