#ifndef BOTTOM_PANEL_SYSTEM_H
#define BOTTOM_PANEL_SYSTEM_H
#include "system/view_host_system.h"
#include "ui/ui.h"

// The bottom host: the wide band under the game viewport, between the left column and the utility panel. Its tabs lay
// their cards out side by side, so the world above stays fully in view. STYLES: pick a render style and save the live values
// as one. SETTINGS: tune the live style's values. EFFECTS: the effects on top of any style (CRT, cel, bloom, custom filter) and their
// tuning. Loads bottom_panel.xml onto bottom_panel_viewport.
void InitBottomPanel(void);

// Destroy the bottom panel and clear its cached UI references.
void DestroyBottomPanel(void);

// Draw the panel (its fields are bound, so the view host's binding refresh keeps them current).
void DrawBottomPanel(void);

UIElement *GetBottomPanelRoot(void);

// Get the panel system instance.
struct ViewHostSystem *GetBottomPanelViewHost(void);

#endif
