#ifndef DROPDOWN_H
#define DROPDOWN_H

#include <stdbool.h>
#include "input/pointer_input.h" // InputFrame
#include "system/view_host_system.h"
#include "ui/ui.h"

// The shared dropdown list: a card of items that opens under a button (or above it when there is no room below) on
// that button's panel, drawn over every panel. Hovering an item reports it (for a live preview), clicking one picks
// it, and Esc or a click anywhere else closes it without a pick (the owner reverts its preview). Only one list is open
// at a time; the items come from the owner through a label callback, so any list can use it (dropdown.xml).

#define DROPDOWN_MAX_ITEMS 32 // Item slots in dropdown.xml

// What to open: the items, which one is selected, and the owner's callbacks (each receives `user`).
typedef struct DropdownDesc
{
    UIElement *anchor;                          // The button it opens from (the list takes its width)
    ViewHostSystem *host;                       // The panel the button is in (the list is laid out on its viewport)
    int count;                                  // Items, at most DROPDOWN_MAX_ITEMS
    const char *(*label)(int index, void *user); // An item's text
    int selected;                               // The lit item while none is hovered, or -1
    void (*on_hover)(int index, void *user);    // The pointer moved onto an item, or off every item (-1); may be NULL
    void (*on_pick)(int index, void *user);     // An item was clicked (the list has closed)
    void (*on_cancel)(void *user);              // Closed without a pick; may be NULL
    void *user;
} DropdownDesc;

// Mark `button` as one that opens a list: the dropdown mark at its right edge (UIIcon_DrawDropdownMark). Every
// dropdown button calls this once when it is wired. NULL-safe.
void Dropdown_MarkButton(UIElement *button);

// Open the list for `desc`. Opening it from the button it is already open on closes it instead (a second click on a
// dropdown button toggles it), without a pick.
void Dropdown_Open(const DropdownDesc *desc);

// Close the list without a pick (on_cancel runs). Nothing happens when it is closed.
void Dropdown_Cancel(void);

// True while the list is open.
bool Dropdown_IsOpen(void);

// True while the list is open and `pixel` is over it (input there belongs to the UI).
bool Dropdown_ContainsPixel(Vector2d pixel);

// Per-frame input, before the UI's own: report the hovered item, and close on Esc or a press outside the list. Call
// from the UI update.
void Dropdown_Update(const InputFrame *input);

// The list's root for the UI's hit-test (NULL while closed), and drawing it over every panel.
UIElement *Dropdown_GetRoot(void);
void Dropdown_Draw(void);

// Free the list (the UI is being rebuilt or shut down). Closes it first without a pick.
void Dropdown_Destroy(void);

#endif
