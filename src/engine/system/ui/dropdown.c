/**********************************************************************************************
*
DROPDOWN MODULE (implementation)
*
The shared dropdown list (dropdown.h, dropdown.xml). The list is a markup card of item slots, hosted
on its own view host over the viewport of the panel that opened it (like the popup menu and the
confirm dialog are hosted over the game viewport), so it draws over that panel and is hit-tested
before it. It is laid out once per open: its width is the button's, its height hugs the items up to
the panel's height (a longer list scrolls), and it sits under the button, or above it when there is
no room below. The owner is told about hovers (a live preview), the pick, or a close without a pick.
*
**********************************************************************************************/
#include "system/ui/dropdown.h"

#include <stdint.h> // intptr_t (item indices)
#include <stdio.h>  // snprintf (item ids)
#include "raylib.h" // IsKeyPressed / SetExitKey (Esc closes the list instead of the game)
#include "common/log.h"
#include "system/ui/panel_shared.h"
#include "system/ui/ui_icons.h" // UIIcon_DrawDropdownMark
#include "system/ui/ui_loader.h"
#include "system/ui_palette.h"
#include "system/ui_system.h" // UpdateUISpace, UI_COMPONENTS_DIR
#include "system/viewport_system.h"

static ViewHostSystem *s_host = NULL;     // The list's own host, over s_viewport
static ViewportRegion *s_viewport = NULL; // The viewport the host was built on (rebuilt for another panel's)
static UIElement *s_list = NULL;          // The card
static UIElement *s_items[DROPDOWN_MAX_ITEMS];
static DropdownDesc s_desc;   // What is open (valid while s_open)
static bool s_open = false;
static int s_hovered = -1;    // The item under the pointer, or -1
// The button whose list a press on that same button just closed: its click (on release) must not reopen the list.
static UIElement *s_closed_anchor = NULL;

// Free the host and forget its elements.
static void Dropdown_FreeHost(void)
{
    ViewHostSystem *host = s_host;
    s_host = NULL;
    s_viewport = NULL;
    s_list = NULL;
    for (int i = 0; i < DROPDOWN_MAX_ITEMS; i++)
    {
        s_items[i] = NULL;
    }
    ViewHostSystem_Destroy(host); // NULL-safe
}

// Close the list and tell the owner: on_pick(`picked`) when an item was picked, else on_cancel. The owner's callbacks
// run after the list is closed, so they may open another list.
static void Dropdown_Close(int picked)
{
    if (!s_open)
    {
        return;
    }
    s_open = false;
    s_hovered = -1;
    if (s_host && s_host->root)
    {
        s_host->root->is_enabled = false;
    }
    SetExitKey(KEY_ESCAPE); // raylib's default exit key again
    DropdownDesc desc = s_desc;
    if (picked >= 0 && desc.on_pick)
    {
        desc.on_pick(picked, desc.user);
    }
    else if (picked < 0 && desc.on_cancel)
    {
        desc.on_cancel(desc.user);
    }
}

// An item was clicked (its index arrives through interaction_user_data): pick it.
static void Dropdown_OnItemClick(UIElement *item)
{
    if (item && s_open)
    {
        Dropdown_Close((int)(intptr_t)item->interaction_user_data);
    }
}

// Query for an item's highlight: 1 for the hovered item, or for the selected one while none is hovered.
static BindingValue Dropdown_QueryItem(int key)
{
    int lit = (s_hovered >= 0) ? s_hovered : s_desc.selected;
    return (BindingValue){ .type = BIND_INT, .as.i = (s_open && key == lit) ? 1 : 0 };
}

// Build the host over `viewport` (once; again only when a list opens from another panel's viewport): load the markup,
// re-parent it under a transparent, hidden root and wire the item slots. False when the markup cannot be loaded.
static bool Dropdown_EnsureHost(ViewportRegion *viewport)
{
    if (s_host && s_viewport == viewport)
    {
        return true;
    }
    Dropdown_FreeHost();
    UIElement *markup = UILoader_LoadFromFileWithResolvers(UI_COMPONENTS_DIR "/dropdown.xml", UIPalette_GetActive(),
                                                           NULL, NULL, NULL, NULL);
    if (!markup)
    {
        LOG_ERROR("Dropdown: failed to load dropdown.xml; dropdowns will not open\n");
        return false;
    }
    s_host = ViewHostSystem_Create(viewport, 1.0f, ZERO_VECTOR_2D, UIPalette_GetActive(), UI_SPACING_NONE);
    if (!s_host)
    {
        DisposeUIElement(markup);
        return false;
    }
    s_viewport = viewport;
    ViewHostSystem_InitRoot(s_host);
    s_host->root->colour_fill = COLOURLESS_RGBA; // Only the card shows
    s_host->root->is_enabled = false;            // Hidden until opened
    AddElementToTree(markup, s_host->root);

    s_list = PanelShared_Find(markup, "Dropdown", "dropdown_list");
    for (int i = 0; i < DROPDOWN_MAX_ITEMS; i++)
    {
        char id[24];
        snprintf(id, sizeof id, "dropdown_item_%d", i);
        s_items[i] = PanelShared_Find(markup, "Dropdown", id);
        PanelShared_SetupBoundChip(s_items[i], "", Dropdown_OnItemClick, (void *)(intptr_t)i, Dropdown_QueryItem, i);
    }
    if (!s_list)
    {
        Dropdown_FreeHost();
        return false;
    }
    s_list->is_draggable = false;
    return true;
}

// A screen pixel in the list host's local UI coordinates (through the viewport, as the popup menu places itself).
static Vector2d Dropdown_PixelToLocal(Vector2d pixel)
{
    Vector2d viewport_point = TransformCoordinates(s_viewport->tunnel.dest_to_source_mtx, pixel);
    return ViewHostSystem_ViewportToLocal(s_host, viewport_point);
}

// Lay the root out with its top-left at `position` (local UI coordinates); the card follows it.
static void Dropdown_PlaceAt(Vector2d position)
{
    s_host->root->authored_offset = (Offset){position, OFFSET_FIXED};
    s_host->root->resolved_offset = (Offset){position, OFFSET_FIXED};
    UpdateUISpace(s_host->root, s_host->seed_box);
}

void Dropdown_MarkButton(UIElement *button)
{
    if (button)
    {
        button->on_draw = UIIcon_DrawDropdownMark;
    }
}

void Dropdown_Open(const DropdownDesc *desc)
{
    if (!desc || !desc->anchor || !desc->host || !desc->host->viewport || !desc->label)
    {
        return;
    }
    // A second click on the open list's button closes it (the press already did, outside the list: see Update).
    if (desc->anchor == s_closed_anchor)
    {
        s_closed_anchor = NULL;
        return;
    }
    if (s_open)
    {
        bool same = (desc->anchor == s_desc.anchor);
        Dropdown_Close(-1);
        if (same)
        {
            return;
        }
    }
    if (!Dropdown_EnsureHost(desc->host->viewport))
    {
        return;
    }
    s_desc = *desc;
    s_desc.count = (desc->count < DROPDOWN_MAX_ITEMS) ? desc->count : DROPDOWN_MAX_ITEMS;
    s_hovered = -1;

    // One slot per item, the rest hidden.
    for (int i = 0; i < DROPDOWN_MAX_ITEMS; i++)
    {
        if (i < s_desc.count)
        {
            PanelShared_SetButtonText(s_items[i], s_desc.label(i, s_desc.user));
        }
        SetEnabledState(s_items[i], i < s_desc.count);
    }

    // The button's box in local coordinates; the card takes its width, and its height hugs the items up to the panel.
    Vector2d anchor_top = Dropdown_PixelToLocal(desc->anchor->screen_box.coords);
    Vector2d anchor_bottom = Dropdown_PixelToLocal((Vector2d){desc->anchor->screen_box.coords.x,
                                                              desc->anchor->screen_box.coords.y +
                                                                  desc->anchor->screen_box.dimensions.y});
    float panel_height = s_host->seed_box.dimensions.y;
    s_list->size = (Size){{desc->anchor->local_box.dimensions.x, panel_height}, AXIS_FIXED, AXIS_HUG};
    s_list->scroll_offset = ZERO_VECTOR_2D; // A reopened list starts at its top

    // Measure at the top of the panel (the most room), then place it: under the button when it fits, else above it
    // when that fits, else as low as it fits (over the button).
    s_host->root->is_enabled = true;
    Dropdown_PlaceAt((Vector2d){anchor_top.x, 0.0f});
    float height = s_list->local_box.dimensions.y;
    float y = anchor_bottom.y;
    if (y + height > panel_height)
    {
        y = (anchor_top.y - height >= 0.0f) ? anchor_top.y - height : fmaxf(0.0f, panel_height - height);
    }
    Dropdown_PlaceAt((Vector2d){anchor_top.x, y});
    s_open = true;
    SetExitKey(KEY_NULL); // Esc closes the list while it is open, not the game
}

void Dropdown_Cancel(void)
{
    Dropdown_Close(-1);
}

bool Dropdown_IsOpen(void)
{
    return s_open;
}

bool Dropdown_ContainsPixel(Vector2d pixel)
{
    if (!s_open || !s_list)
    {
        return false;
    }
    UIBox box = s_list->screen_box;
    return pixel.x >= box.coords.x && pixel.x < box.coords.x + box.dimensions.x && pixel.y >= box.coords.y &&
           pixel.y < box.coords.y + box.dimensions.y;
}

void Dropdown_Update(const InputFrame *input)
{
    if (!input)
    {
        return;
    }
    bool pressed = input->left_pressed || input->right_pressed;
    if (pressed)
    {
        s_closed_anchor = NULL; // A new press: an earlier close no longer swallows a click
    }
    if (!s_open)
    {
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE))
    {
        Dropdown_Close(-1);
        return;
    }
    Vector2d pointer = input->pointer_position;
    if (pressed && !Dropdown_ContainsPixel(pointer))
    {
        // A press anywhere else closes the list; a press on its own button must not reopen it on release.
        UIBox anchor = s_desc.anchor->screen_box;
        bool on_anchor = pointer.x >= anchor.coords.x && pointer.x < anchor.coords.x + anchor.dimensions.x &&
                         pointer.y >= anchor.coords.y && pointer.y < anchor.coords.y + anchor.dimensions.y;
        s_closed_anchor = on_anchor ? s_desc.anchor : NULL;
        Dropdown_Close(-1);
        return;
    }

    // Which item is under the pointer (the list clips scrolled-out items, so the hit-test only finds visible ones).
    int hovered = -1;
    UIElement *under = Dropdown_ContainsPixel(pointer) ? GetElementAt(s_host->root, pointer) : NULL;
    for (int i = 0; under && i < s_desc.count; i++)
    {
        if (under == s_items[i] || (under->parent && under->parent == s_items[i]))
        {
            hovered = i;
        }
    }
    if (hovered != s_hovered)
    {
        s_hovered = hovered;
        if (s_desc.on_hover)
        {
            s_desc.on_hover(hovered, s_desc.user);
        }
    }
}

UIElement *Dropdown_GetRoot(void)
{
    return (s_open && s_host) ? s_host->root : NULL;
}

void Dropdown_Draw(void)
{
    if (s_open && s_host)
    {
        ViewHostSystem_Draw(s_host);
    }
}

void Dropdown_Destroy(void)
{
    Dropdown_Close(-1);
    s_closed_anchor = NULL;
    Dropdown_FreeHost();
}
