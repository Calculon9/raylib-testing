/**********************************************************************************************
*
BOTTOM PANEL SYSTEM MODULE (implementation)
*
The bottom host (bottom_panel.xml on bottom_panel_viewport). LOOK tab: every setting of the live
render style (post_process.h), shown and edited through the settings table (PostFX_Fields), so the
tab carries no code per setting. Editing a value makes a custom look (no style chip is then
highlighted) and turns the pass on, so it shows at once.
*
**********************************************************************************************/
#include "system/ui/bottom_panel_system.h"

#include <stdint.h> // intptr_t (chip keys)
#include <stdio.h>  // snprintf (element ids)
#include <string.h>
#include "colour/colour.h" // Colour_FormatText / Colour_ParseText (colour settings)
#include "system/post_process.h"
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h" // UpdateUISpace
#include "system/viewport_system.h"

static ViewHostSystem *bottom_panel = NULL;

// ----------------------------------------------------------------------------------------
// LOOK tab
// ----------------------------------------------------------------------------------------
// A number or colour setting is a field bound as "look.<key>" (its binding key is its settings-table row). A choice is
// a row of chip slots with ids "look_<key>_<n>", labelled and wired here (each chip's key is its row x LOOK_CHIP_STRIDE
// + the choice).

#define LOOK_CHIP_STRIDE 16 // Above any setting's choice count
#define LOOK_COLOUR_TEXT 16 // Bytes of a colour field's text ("#RRGGBB" and the terminator)
#define LOOK_MAX_FIELDS 64  // Above the settings table's length

static char look_colour_text[LOOK_MAX_FIELDS][LOOK_COLOUR_TEXT]; // Colour field text (the binding copies it at once)

// The settings table row at `index`, or NULL.
static const PostFxField *Look_Field(int index)
{
    int count = 0;
    const PostFxField *fields = PostFX_Fields(&count);
    return (index >= 0 && index < count && index < LOOK_MAX_FIELDS) ? &fields[index] : NULL;
}

// Query for a number or colour setting of the live look (`key` = its table row).
static BindingValue Look_Query(int key)
{
    const PostFxField *field = Look_Field(key);
    if (!field)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    PostFxParams params = PostFX_GetParams();
    const unsigned char *base = (const unsigned char *)&params;
    if (field->kind == POSTFX_FIELD_COLOUR)
    {
        const float *rgb = (const float *)(base + field->offset);
        ColourRgba colour = {(unsigned char)(rgb[0] * 255.0f + 0.5f), (unsigned char)(rgb[1] * 255.0f + 0.5f),
                             (unsigned char)(rgb[2] * 255.0f + 0.5f), 255};
        Colour_FormatText(colour, look_colour_text[key], LOOK_COLOUR_TEXT);
        return (BindingValue){ .type = BIND_STRING, .as.s = look_colour_text[key] };
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = *(const float *)(base + field->offset) };
}

// Commit a number or colour setting: the live look with that value, clamped to the setting's range (the field then
// re-reads the clamped value). Editing also turns the pass on, so the change shows at once.
static bool Look_Write(int key, BindingValue value)
{
    const PostFxField *field = Look_Field(key);
    if (!field)
    {
        return false;
    }
    PostFxParams params = PostFX_GetParams();
    unsigned char *base = (unsigned char *)&params;
    if (field->kind == POSTFX_FIELD_COLOUR)
    {
        ColourRgba colour;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &colour))
        {
            return false; // Reject: the field reverts.
        }
        float *rgb = (float *)(base + field->offset);
        rgb[0] = (float)colour.r / 255.0f;
        rgb[1] = (float)colour.g / 255.0f;
        rgb[2] = (float)colour.b / 255.0f;
    }
    else if (field->kind == POSTFX_FIELD_NUMBER && value.type == BIND_FLOAT)
    {
        *(float *)(base + field->offset) = value.as.f;
    }
    else
    {
        return false;
    }
    PostFX_SetParams(&params);
    PostFX_SetEnabled(true);
    return true;
}

// Query for a choice chip's highlight: 1 while its setting has that choice.
static BindingValue Look_QueryChoice(int key)
{
    const PostFxField *field = Look_Field(key / LOOK_CHIP_STRIDE);
    PostFxParams params = PostFX_GetParams();
    int value = field ? *(const int *)((const unsigned char *)&params + field->offset) : -1;
    return (BindingValue){ .type = BIND_INT, .as.i = (value == key % LOOK_CHIP_STRIDE) ? 1 : 0 };
}

// A choice chip was clicked: give its setting that choice (the chip's key arrives through interaction_user_data).
static void Look_HandleChoiceClick(UIElement *chip)
{
    if (!chip)
    {
        return;
    }
    int key = (int)(intptr_t)chip->interaction_user_data;
    const PostFxField *field = Look_Field(key / LOOK_CHIP_STRIDE);
    if (!field || field->kind != POSTFX_FIELD_CHOICE)
    {
        return;
    }
    PostFxParams params = PostFX_GetParams();
    *(int *)((unsigned char *)&params + field->offset) = key % LOOK_CHIP_STRIDE;
    PostFX_SetParams(&params);
    PostFX_SetEnabled(true);
}

// Acquire the LOOK tab's elements from the settings table: each number field's display precision (the loader attaches
// bindings with precision 0: whole-number settings keep it, angles show one decimal, the rest two), and each choice's
// chips (label, click and highlight). A setting the markup has no slot for is skipped quietly.
static void Look_RegisterElements(UIElement *root)
{
    int count = 0;
    const PostFxField *fields = PostFX_Fields(&count);
    char id[48];
    for (int i = 0; i < count && i < LOOK_MAX_FIELDS; i++)
    {
        const PostFxField *field = &fields[i];
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            snprintf(id, sizeof id, "look_%s", field->key);
            UIElement *box = UILoader_FindById(root, id);
            if (box && box->data.textbox.binding)
            {
                bool angle = field->maximum >= 90.0f && field->minimum <= -90.0f;
                box->data.textbox.binding->precision = field->whole ? 0 : (angle ? 1 : 2);
            }
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            for (int c = 0; c < field->choice_count && c < LOOK_CHIP_STRIDE; c++)
            {
                snprintf(id, sizeof id, "look_%s_%d", field->key, c);
                int key = (i * LOOK_CHIP_STRIDE) + c;
                PanelShared_SetupBoundChip(UILoader_FindById(root, id), field->choices[c].label,
                                           Look_HandleChoiceClick, (void *)(intptr_t)key, Look_QueryChoice, key);
            }
        }
    }
}

// ----------------------------------------------------------------------------------------
// Panel
// ----------------------------------------------------------------------------------------

// Resolve a binding name from the markup: "look.<key>", a number or colour setting of the settings table.
static UIBinding Bottom_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    const char prefix[] = "look.";
    const PostFxField *field = (binding_string && !strncmp(binding_string, prefix, sizeof prefix - 1))
                                   ? PostFX_FindField(binding_string + sizeof prefix - 1)
                                   : NULL;
    if (!field || field->kind == POSTFX_FIELD_CHOICE)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
    int count = 0;
    int index = (int)(field - PostFX_Fields(&count));
    return (UIBinding){
        .kind = UI_BIND_SRC_QUERY,
        .query = Look_Query,
        .query_key = index,
        .value_type = (field->kind == POSTFX_FIELD_COLOUR) ? BIND_STRING : BIND_FLOAT,
        .write = Look_Write,
        .write_key = index,
    };
}

// The panel has no command buttons; every action name resolves to none.
static int Bottom_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)cmd_string;
    (void)ctx;
    return 0;
}

// Build the Bottom panel: load bottom_panel.xml and mount it on the bottom viewport through the shared panel builder,
// then lay it out over the valid viewport space.
void InitBottomPanel(void)
{
    const PanelMarkupDesc desc = {
        .file = UI_COMPONENTS_DIR "/bottom_panel.xml",
        .viewport = &bottom_panel_viewport,
        .host_padding = {5.0f, 5.0f},
        .resolve_binding = Bottom_ResolveBinding,
        .resolve_command = Bottom_ResolveCommand,
        .on_view_selected = ViewHostSystem_HandleViewSelected, // Tab clicks
    };
    ViewSelector *selector = NULL;
    UIElement *root = NULL;
    bottom_panel = PanelShared_BuildFromMarkup(&desc, &selector, &root);
    if (!bottom_panel)
    {
        return;
    }
    Look_RegisterElements(root);
    UpdateUISpace(bottom_panel->root, bottom_panel->seed_box);
}

// Destroy the bottom panel and clear its cached text.
void DestroyBottomPanel(void)
{
    ViewHostSystem *panel = bottom_panel;
    bottom_panel = NULL;
    ViewHostSystem_Destroy(panel);
    memset(look_colour_text, 0, sizeof look_colour_text);
}

// Draw the panel (its fields and chips are bound, so the view host's binding refresh keeps them current).
void DrawBottomPanel(void)
{
    if (bottom_panel)
    {
        ViewHostSystem_Draw(bottom_panel);
    }
}

UIElement *GetBottomPanelRoot(void)
{
    return bottom_panel ? bottom_panel->root : NULL;
}

ViewHostSystem *GetBottomPanelViewHost(void)
{
    return bottom_panel;
}
