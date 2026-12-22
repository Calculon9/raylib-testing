/**********************************************************************************************
*
TOOL OPTIONS MODULE (implementation)
*
The tool options card (tool_options.h, tool_options.xml). It follows the dropdown list's pattern: a markup card on its
own view host, hidden until opened, laid out once per open and hit-tested before the panels. The difference is the
host's viewport: the card is hosted over the game viewport (as the popup menu is), because it opens to the right of
the toolbar, outside the toolbar's own narrow viewport.
*
**********************************************************************************************/
#include "system/ui/tool_options.h"

#include <string.h>
#include "raylib.h" // IsKeyPressed / SetExitKey (Esc closes the card instead of the game)
#include "common/log.h"
#include "system/graphics_settings.h" // The Nudge strength it edits
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/ui_palette.h"
#include "system/ui_system.h" // UpdateUISpace, UI_COMPONENTS_DIR
#include "system/view_host_system.h"
#include "system/viewport_system.h"

static ViewHostSystem *s_host = NULL; // The card's own host, over the game viewport
static UIElement *s_card = NULL;      // The card
static UIElement *s_anchor = NULL;    // The button it is open on (NULL while closed)
// The button whose card a press on that same button just closed: its right-click must not reopen the card.
static UIElement *s_closed_anchor = NULL;
// Gap in pixels between the button and the card.
#define TOOL_OPTIONS_GAP_PX 4.0f

// The Nudge strength field's binding: read and write the setting (the setter clamps it, and the field re-reads the
// clamped value).
static BindingValue ToolOptions_QueryNudge(int key)
{
    (void)key;
    return (BindingValue){.type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->nudge_strength};
}

static bool ToolOptions_WriteNudge(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetNudgeStrength(value.as.f);
    return true;
}

// Resolve the card's binding names (only "nudge.strength"); anything else is unresolved.
static UIBinding ToolOptions_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    if (binding_string && !strcmp(binding_string, "nudge.strength"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = ToolOptions_QueryNudge,
            .value_type = BIND_FLOAT,
            .write = ToolOptions_WriteNudge,
        };
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

// Free the host and forget its elements.
static void ToolOptions_FreeHost(void)
{
    ViewHostSystem *host = s_host;
    s_host = NULL;
    s_card = NULL;
    ViewHostSystem_Destroy(host); // NULL-safe
}

// Build the host over the game viewport (once): load the markup, re-parent it under a transparent, hidden root and make
// the strength field a slider over its range. False when the markup cannot be loaded.
static bool ToolOptions_EnsureHost(void)
{
    if (s_host)
    {
        return true;
    }
    UIElement *markup = UILoader_LoadFromFileWithResolvers(UI_COMPONENTS_DIR "/tool_options.xml", UIPalette_GetActive(),
                                                           ToolOptions_ResolveBinding, NULL, NULL, NULL);
    if (!markup)
    {
        LOG_ERROR("ToolOptions: failed to load tool_options.xml; the card will not open\n");
        return false;
    }
    s_host = ViewHostSystem_Create(&game_viewport, 1.0f, ZERO_VECTOR_2D, UIPalette_GetActive(), UI_SPACING_NONE);
    if (!s_host)
    {
        DisposeUIElement(markup);
        return false;
    }
    ViewHostSystem_InitRoot(s_host);
    s_host->root->colour_fill = COLOURLESS_RGBA; // Only the card shows
    s_host->root->is_enabled = false;            // Hidden until opened
    AddElementToTree(markup, s_host->root);

    s_card = PanelShared_Find(markup, "ToolOptions", "tool_options_card");
    UIElement *strength = PanelShared_Find(markup, "ToolOptions", "nudge_strength");
    if (!s_card || !strength)
    {
        ToolOptions_FreeHost();
        return false;
    }
    s_card->is_draggable = false;
    if (strength->data.textbox.binding)
    {
        strength->data.textbox.binding->precision = 1; // One decimal: 6.0
    }
    // A slider across the setting's range; no toggle (a click types a value), neutral at the low end.
    UIElement_ConfigureSlider(strength, (UISlider){.minimum = GRAPHICS_NUDGE_STRENGTH_MIN,
                                                   .maximum = GRAPHICS_NUDGE_STRENGTH_MAX,
                                                   .neutral = GRAPHICS_NUDGE_STRENGTH_MIN});
    return true;
}

// Close the card.
static void ToolOptions_Close(void)
{
    if (!s_anchor)
    {
        return;
    }
    s_anchor = NULL;
    if (s_host && s_host->root)
    {
        s_host->root->is_enabled = false;
    }
    SetExitKey(KEY_ESCAPE); // raylib's default exit key again
}

// Lay the root out with its top-left at `position` (local UI coordinates); the card follows it.
static void ToolOptions_PlaceAt(Vector2d position)
{
    s_host->root->authored_offset = (Offset){position, OFFSET_FIXED};
    s_host->root->resolved_offset = (Offset){position, OFFSET_FIXED};
    UpdateUISpace(s_host->root, s_host->seed_box);
}

void ToolOptions_OpenNudge(UIElement *anchor)
{
    if (!anchor)
    {
        return;
    }
    // A second right-click on the open card's button closes it (the press already did, outside the card: see Update).
    if (anchor == s_closed_anchor)
    {
        s_closed_anchor = NULL;
        return;
    }
    if (s_anchor)
    {
        bool same = (anchor == s_anchor);
        ToolOptions_Close();
        if (same)
        {
            return;
        }
    }
    if (!ToolOptions_EnsureHost())
    {
        return;
    }
    // Beside the button: its right edge in window pixels, in the host's local coordinates (through the viewport, as the
    // popup menu places itself).
    const UIBox box = anchor->screen_box;
    Vector2d pixel = {box.coords.x + box.dimensions.x + TOOL_OPTIONS_GAP_PX, box.coords.y};
    Vector2d viewport_point = TransformCoordinates(game_viewport.tunnel.dest_to_source_mtx, pixel);
    Vector2d local = ViewHostSystem_ViewportToLocal(s_host, viewport_point);

    // Measure, then keep the card inside the host vertically (a button near the bottom would push it out).
    s_host->root->is_enabled = true;
    ToolOptions_PlaceAt(local);
    float overflow = (local.y + s_card->local_box.dimensions.y) - s_host->seed_box.dimensions.y;
    if (overflow > 0.0f)
    {
        local.y = fmaxf(0.0f, local.y - overflow);
        ToolOptions_PlaceAt(local);
    }
    s_anchor = anchor;
    SetExitKey(KEY_NULL); // Esc closes the card while it is open, not the game
}

bool ToolOptions_IsOpen(void)
{
    return s_anchor != NULL;
}

bool ToolOptions_ContainsPixel(Vector2d pixel)
{
    if (!s_anchor || !s_card)
    {
        return false;
    }
    UIBox box = s_card->screen_box;
    return pixel.x >= box.coords.x && pixel.x < box.coords.x + box.dimensions.x && pixel.y >= box.coords.y &&
           pixel.y < box.coords.y + box.dimensions.y;
}

void ToolOptions_Update(const InputFrame *input)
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
    if (!s_anchor)
    {
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE))
    {
        ToolOptions_Close();
        return;
    }
    Vector2d pointer = input->pointer_position;
    if (pressed && !ToolOptions_ContainsPixel(pointer))
    {
        // A press anywhere else closes the card; a press on its own button must not reopen it in the same frame.
        UIBox anchor = s_anchor->screen_box;
        bool on_anchor = pointer.x >= anchor.coords.x && pointer.x < anchor.coords.x + anchor.dimensions.x &&
                         pointer.y >= anchor.coords.y && pointer.y < anchor.coords.y + anchor.dimensions.y;
        s_closed_anchor = on_anchor ? s_anchor : NULL;
        ToolOptions_Close();
    }
}

UIElement *ToolOptions_GetRoot(void)
{
    return (s_anchor && s_host) ? s_host->root : NULL;
}

void ToolOptions_Draw(void)
{
    if (s_anchor && s_host)
    {
        ViewHostSystem_Draw(s_host);
    }
}

void ToolOptions_Destroy(void)
{
    ToolOptions_Close();
    s_closed_anchor = NULL;
    ToolOptions_FreeHost();
}
