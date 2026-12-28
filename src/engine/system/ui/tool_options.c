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

#include <stdio.h>  // snprintf (the title)
#include <string.h>
#include "raylib.h" // IsKeyPressed / SetExitKey (Esc closes the card instead of the game)
#include "common/log.h"
#include "system/graphics_settings.h" // The tool settings it edits (GraphicsToolSetting)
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
// Prefix of the card's binding names: "tool." then a tool setting's settings-file key (GraphicsToolSettingInfo.key).
#define TOOL_OPTIONS_BINDING_PREFIX "tool."

// Each section of the card: its markup id and its title.
static const struct
{
    const char *id;
    const char *title;
} s_sections[TOOL_OPTIONS_COUNT] = {
    [TOOL_OPTIONS_NUDGE] = {"tool_options_nudge", "NUDGE"}, // Upper case, as the loader writes title labels
    [TOOL_OPTIONS_BLAST] = {"tool_options_blast", "BLAST"},
    [TOOL_OPTIONS_MATTER_PAINT] = {"tool_options_matter_paint", "MATTER PAINT"},
    [TOOL_OPTIONS_PLAY] = {"tool_options_play", "PLAY"},
    [TOOL_OPTIONS_TRANSFORM] = {"tool_options_transform", "TRANSFORM"},
};
// Each setting's field (markup id), made a slider over the setting's range when the card is built.
static const struct
{
    const char *id;
    GraphicsToolSetting setting;
} s_fields[] = {
    {"nudge_strength", GRAPHICS_TOOL_NUDGE_STRENGTH},
    {"blast_radius", GRAPHICS_TOOL_BLAST_RADIUS},
    {"blast_speed", GRAPHICS_TOOL_BLAST_SPEED},
    {"paint_radius", GRAPHICS_TOOL_PAINT_RADIUS},
    {"paint_depth", GRAPHICS_TOOL_PAINT_DEPTH},
    {"play_walk_speed", GRAPHICS_TOOL_PLAY_WALK_SPEED},
    {"play_eye_height", GRAPHICS_TOOL_PLAY_EYE_HEIGHT},
    {"play_camera_distance", GRAPHICS_TOOL_PLAY_CAMERA_DISTANCE},
    {"play_shoulder", GRAPHICS_TOOL_PLAY_SHOULDER},
    {"transform_move_snap", GRAPHICS_TOOL_TRANSFORM_MOVE_SNAP},
    {"transform_turn_snap", GRAPHICS_TOOL_TRANSFORM_TURN_SNAP},
    {"transform_scale_snap", GRAPHICS_TOOL_TRANSFORM_SCALE_SNAP},
};
// Each on / off chip (markup id): a click flips the 0 / 1 setting, and the chip's fill shows it (amber while on).
static struct
{
    const char *id;
    GraphicsToolSetting setting;
    UIElement *element; // Found when the card is built; the click handler tells the chips apart by it
} s_chips[] = {
    {"paint_surface", GRAPHICS_TOOL_PAINT_SURFACE, NULL},
    {"play_third_person", GRAPHICS_TOOL_PLAY_THIRD_PERSON, NULL},
    {"play_gizmos", GRAPHICS_TOOL_PLAY_GIZMOS, NULL},
    {"play_crosshair", GRAPHICS_TOOL_PLAY_CROSSHAIR, NULL},
    {"transform_snap", GRAPHICS_TOOL_TRANSFORM_SNAP, NULL},
    {"transform_median", GRAPHICS_TOOL_TRANSFORM_MEDIAN, NULL},
};
static UIElement *s_section_elements[TOOL_OPTIONS_COUNT]; // The sections (one shown at a time)
static UIElement *s_title = NULL;                         // The card's title

// A setting field's binding: read and write the tool setting its key names (the setter clamps the value, and the field
// re-reads the clamped value).
static BindingValue ToolOptions_Query(int key)
{
    return (BindingValue){.type = BIND_FLOAT, .as.f = GraphicsSettings_Get()->tools[key]};
}

static bool ToolOptions_Write(int key, BindingValue value)
{
    if (value.type != BIND_FLOAT)
    {
        return false; // Reject: the field reverts.
    }
    GraphicsSettings_SetTool((GraphicsToolSetting)key, value.as.f);
    return true;
}

// A chip's state (1 on, 0 off) for its fill; the key is its setting.
static BindingValue ToolOptions_QueryChip(int key)
{
    return (BindingValue){.type = BIND_INT, .as.i = (GraphicsSettings_Get()->tools[key] >= 0.5f) ? 1 : 0};
}
// A click on a chip: flip its setting (kept in settings.json with the others).
static void ToolOptions_ToggleChip(UIElement *button)
{
    for (size_t i = 0; i < sizeof s_chips / sizeof s_chips[0]; i++)
    {
        if (s_chips[i].element == button)
        {
            const bool on = GraphicsSettings_Get()->tools[s_chips[i].setting] >= 0.5f;
            GraphicsSettings_SetTool(s_chips[i].setting, on ? 0.0f : 1.0f);
            return;
        }
    }
}
// Resolve the card's binding names, "tool.<setting key>" for each tool setting; anything else is unresolved.
static UIBinding ToolOptions_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    const size_t prefix_length = strlen(TOOL_OPTIONS_BINDING_PREFIX);
    if (binding_string && !strncmp(binding_string, TOOL_OPTIONS_BINDING_PREFIX, prefix_length))
    {
        for (int i = 0; i < GRAPHICS_TOOL_SETTING_COUNT; i++)
        {
            if (!strcmp(binding_string + prefix_length, GraphicsSettings_ToolSettingInfo((GraphicsToolSetting)i)->key))
            {
                return (UIBinding){.kind = UI_BIND_SRC_QUERY,
                                   .query = ToolOptions_Query,
                                   .query_key = i,
                                   .value_type = BIND_FLOAT,
                                   .write = ToolOptions_Write,
                                   .write_key = i};
            }
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

// Free the host and forget its elements.
static void ToolOptions_FreeHost(void)
{
    ViewHostSystem *host = s_host;
    s_host = NULL;
    s_card = NULL;
    s_title = NULL;
    for (int i = 0; i < TOOL_OPTIONS_COUNT; i++)
    {
        s_section_elements[i] = NULL;
    }
    for (size_t i = 0; i < sizeof s_chips / sizeof s_chips[0]; i++)
    {
        s_chips[i].element = NULL;
    }
    ViewHostSystem_Destroy(host); // NULL-safe
}

// Build the host over the game viewport (once): load the markup, re-parent it under a transparent, hidden root and make
// each setting field a slider over its setting's range. False when the markup cannot be loaded or lacks an element.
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
    s_title = PanelShared_Find(markup, "ToolOptions", "tool_options_title");
    bool complete = s_card && s_title;
    for (int i = 0; i < TOOL_OPTIONS_COUNT; i++)
    {
        s_section_elements[i] = PanelShared_Find(markup, "ToolOptions", s_sections[i].id);
        complete = complete && s_section_elements[i];
    }
    if (!complete)
    {
        ToolOptions_FreeHost();
        return false;
    }
    s_card->is_draggable = false;
    for (size_t i = 0; i < sizeof s_fields / sizeof s_fields[0]; i++)
    {
        UIElement *field = PanelShared_Find(markup, "ToolOptions", s_fields[i].id);
        const GraphicsToolSettingInfo *info = GraphicsSettings_ToolSettingInfo(s_fields[i].setting);
        if (!field || !info)
        {
            continue; // Logged by PanelShared_Find; the rest of the card still works
        }
        PanelShared_SetPrecision(field, 2); // Two decimals: 0.35, 6.00
        // A slider across the setting's range; no toggle (a click types a value), neutral at the low end.
        UIElement_ConfigureSlider(field, (UISlider){.minimum = info->minimum, .maximum = info->maximum,
                                                    .neutral = info->minimum});
    }
    // The on / off chips (SURFACE ONLY, THIRD PERSON, SHOW GIZMOS): a click flips the setting; the fill shows it.
    for (size_t i = 0; i < sizeof s_chips / sizeof s_chips[0]; i++)
    {
        UIElement *chip = PanelShared_Find(markup, "ToolOptions", s_chips[i].id);
        s_chips[i].element = chip;
        if (!chip)
        {
            continue;
        }
        chip->on_click = ToolOptions_ToggleChip;
        Binding binding = {
            .source = {.kind = BIND_SRC_QUERY, .value_type = BIND_INT, .query = ToolOptions_QueryChip,
                       .query_key = (int)s_chips[i].setting},
        };
        chip->data.button.binding = Binding_Create(binding);
    }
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

void ToolOptions_Open(UIElement *anchor, ToolOptionsSection section)
{
    if (!anchor || (int)section < 0 || section >= TOOL_OPTIONS_COUNT)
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
    // Only this tool's section shows, under its title.
    for (int i = 0; i < TOOL_OPTIONS_COUNT; i++)
    {
        SetEnabledState(s_section_elements[i], i == (int)section);
    }
    snprintf(s_title->data.label.text.string, sizeof s_title->data.label.text.string, "%s", s_sections[section].title);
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
