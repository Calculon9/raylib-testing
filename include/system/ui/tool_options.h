#ifndef TOOL_OPTIONS_H
#define TOOL_OPTIONS_H

#include <stdbool.h>
#include "input/pointer_input.h" // InputFrame
#include "ui/ui.h"

// The tool options card: a small card that opens beside a toolbar tool button on a right-click and holds that tool's
// settings (tool_options.xml). It has one section per tool, and only the right-clicked tool's shows. Each field is a
// slider over a tool setting kept in the settings file (GraphicsToolSetting, system/graphics_settings.h). It is hosted
// over the game viewport, so it sits to the right of the toolbar and draws over every panel. A press anywhere else, or
// Esc, closes it. Only one card is open at a time.

// The card's sections, one per tool with settings.
typedef enum ToolOptionsSection
{
    TOOL_OPTIONS_NUDGE = 0, // Strength
    TOOL_OPTIONS_BLAST,     // Radius and speed
    TOOL_OPTIONS_MATTER_PAINT, // Brush radius and depth (in cells)
    TOOL_OPTIONS_PLAY,      // The play profile: perspective, gizmos, walk speed and eye height
    TOOL_OPTIONS_TRANSFORM, // The transform tool: snap steps, snapping always on, and the pivot of a group
    TOOL_OPTIONS_COUNT
} ToolOptionsSection;

// Open the card beside `anchor` (the button that was right-clicked) showing `section`, or close it when it is already
// open on that button (a second right-click toggles it).
void ToolOptions_Open(UIElement *anchor, ToolOptionsSection section);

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
