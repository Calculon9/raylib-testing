#ifndef TOOL_OPTIONS_H
#define TOOL_OPTIONS_H

#include <stdbool.h>
#include "input/pointer_input.h" // InputFrame
#include "ui/ui.h"

// The tool options card: a small card that opens beside a toolbar tool button on a right-click and holds that tool's
// settings (tool_options.xml). Today it has the Nudge tool's strength, a slider kept in the settings file
// (GraphicsSettings.nudge_strength). It is hosted over the game viewport, so it sits to the right of the toolbar and
// draws over every panel. A press anywhere else, or Esc, closes it. Only one card is open at a time.

// Open the card beside `anchor` (the button that was right-clicked), or close it when it is already open on that button
// (a second right-click toggles it). It shows the Nudge options.
void ToolOptions_OpenNudge(UIElement *anchor);

// True while the card is open, and whether `pixel` is over it (input there belongs to the UI).
bool ToolOptions_IsOpen(void);
bool ToolOptions_ContainsPixel(Vector2d pixel);

// Per-frame input, before the UI's own: close on Esc or a press outside the card. Call from the UI update.
void ToolOptions_Update(const InputFrame *input);

// The card's root for the UI's hit-test (NULL while closed), and drawing it over every panel.
UIElement *ToolOptions_GetRoot(void);
void ToolOptions_Draw(void);

// Free the card (the UI is being rebuilt or shut down). Closes it first.
void ToolOptions_Destroy(void);

#endif
