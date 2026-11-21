#ifndef VISUAL_PANEL_SYSTEM_H
#define VISUAL_PANEL_SYSTEM_H
#include "system/view_host_system.h"
#include "ui/ui.h"

// The left-column "visual" host (below the State Manager): world render style and, as they arrive,
// camera and other look-and-feel controls. Loads visual_panel.xml onto visual_panel_viewport.
void InitVisualPanel(void);

// Destroy the visual panel and clear its cached UI references.
void DestroyVisualPanel(void);

// Refresh the chip highlights, then draw the panel.
void DrawVisualPanel(void);

UIElement *GetVisualPanelRoot(void);

// Get the panel system instance.
struct ViewHostSystem *GetVisualPanelViewHost(void);

#endif
