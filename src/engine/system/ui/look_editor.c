/**********************************************************************************************
*
LOOK EDITOR MODULE (implementation)
*
The Visual panel's STYLES, LOOK and EFFECTS tabs (visual_panel.xml): everything about how the world is
drawn. The host panel loads the markup and hands this module its bindings and its view host.
*
STYLES tab: two pickers, one for the render style and one for the effects preset. Each has a chip per
catalogue entry, a Name field and SAVE AS (Picker_* below, one implementation for both).
LOOK tab: every setting of the live style (post_process.h). EFFECTS tab: every setting of the live
effects. Both are shown and edited through their settings table (PostFX_Fields / PostFX_EffectsFields)
by one implementation (Values_* below), so the tabs carry no code per setting. The palette colours are
not a table setting: the Colours card's < NAME > row steps through the catalogue's palettes (Palette_*).
*
What the tabs show is always what is applied: OFF is the neutral values (not a switch that hides
others), a choice chip is lit only while its choice is in effect, and the lit style or preset chip is
the one the values came from, marked "*" while edited (clicking it again drops the edits). Edits show
at once and are not saved until SAVE AS.
*
**********************************************************************************************/
#include "system/ui/look_editor.h"

#include <ctype.h>  // tolower (saved names)
#include <stdint.h> // intptr_t (chip keys)
#include <stdio.h>  // snprintf (element ids)
#include <string.h>
#include "colour/colour.h"            // Colour_FormatText / Colour_ParseText (colour settings)
#include "system/graphics_settings.h" // The chosen style and effects preset
#include "system/post_process.h"
#include "system/style_catalogue.h"         // The chips, StyleCatalogue_Save / EffectsCatalogue_Save
#include "system/ui/world_manager_system.h" // WorldManager_RefreshStyleChips
#include "system/ui/dropdown.h" // The style, preset, palette and long choice lists
#include "system/ui/panel_shared.h"

static ViewHostSystem *look_host = NULL; // The panel whose markup holds the look tabs (the Visual panel)

// ----------------------------------------------------------------------------------------
// Value sets: the LOOK and EFFECTS tabs
// ----------------------------------------------------------------------------------------
// A value set is one settings table and the live struct it describes. A number or colour setting is a field bound as
// "<prefix>.<key>" with id "<prefix>_<key>"; a choice is a row of chip slots with ids "<prefix>_<key>_<n>", labelled and
// wired here. Every binding key packs the set, the table row and (for a chip) the choice:
// key = (set x VALUES_MAX_FIELDS + row) x VALUES_CHIP_STRIDE + choice.

#define VALUES_CHIP_STRIDE 16 // Above any setting's choice count
#define VALUES_MAX_FIELDS 64  // Above either table's length
#define VALUES_COLOUR_TEXT 16 // Bytes of a colour field's text ("#RRGGBB" and the terminator)

// The live values of either set, so one buffer holds whichever is being edited.
typedef union LiveValues
{
    PostFxParams params;
    PostFxEffects effects;
} LiveValues;

// Copy the live style values into `out`.
static void Values_ReadStyle(LiveValues *out)
{
    out->params = PostFX_GetParams();
}

// Replace the live style values (clamped); any look but the neutral one goes through the pass, so it shows at once.
static void Values_WriteStyle(const LiveValues *in)
{
    PostFX_SetParams(&in->params);
}

// Copy the live effects into `out`.
static void Values_ReadEffects(LiveValues *out)
{
    out->effects = PostFX_GetEffects();
}

// Replace the live effects (clamped).
static void Values_WriteEffects(const LiveValues *in)
{
    PostFX_SetEffects(&in->effects);
}

typedef enum ValueSetId
{
    VALUES_STYLE = 0,
    VALUES_EFFECTS,
    VALUES_SET_COUNT
} ValueSetId;

// One value set: its markup prefixes, its table and how the live struct is read and replaced.
typedef struct ValueSet
{
    const char *binding_prefix; // "style." / "fx."
    const char *id_prefix;      // "style_" / "fx_"
    const PostFxField *(*fields)(int *out_count);
    void (*read)(LiveValues *out);
    void (*write)(const LiveValues *in);
    const void *neutral; // The neutral struct (OFF): each slider's "off" value
} ValueSet;

static const PostFxParams values_neutral_style = POSTFX_PARAMS_NEUTRAL;
static const PostFxEffects values_neutral_effects = POSTFX_EFFECTS_NEUTRAL;
static const ValueSet value_sets[VALUES_SET_COUNT] = {
    {"style.", "style_", PostFX_Fields, Values_ReadStyle, Values_WriteStyle, &values_neutral_style},
    {"fx.", "fx_", PostFX_EffectsFields, Values_ReadEffects, Values_WriteEffects, &values_neutral_effects},
};

// Each number and colour setting's field (id "<prefix><key>"), found once at registration, indexed by set and table
// row; NULL where the markup has no field for it.
static UIElement *values_elements[VALUES_SET_COUNT][VALUES_MAX_FIELDS];
// For a choice shown as a dropdown button (its element above): the choice its text last showed, -1 = not yet shown.
static int values_choice_shown[VALUES_SET_COUNT][VALUES_MAX_FIELDS];

// The field element of a number or colour setting of `set` named `key`, or NULL.
static UIElement *Values_FieldElement(const ValueSet *set, const char *key)
{
    int count = 0;
    const PostFxField *fields = set->fields(&count);
    const PostFxField *field = PostFX_FindField(fields, count, key);
    int row = field ? (int)(field - fields) : -1;
    return (row >= 0 && row < VALUES_MAX_FIELDS) ? values_elements[set - value_sets][row] : NULL;
}

static char values_colour_text[VALUES_SET_COUNT][VALUES_MAX_FIELDS][VALUES_COLOUR_TEXT]; // Colour field text

// The table row a key names (and its set through *out_set), or NULL.
static const PostFxField *Values_Field(int key, const ValueSet **out_set)
{
    int set = key / (VALUES_MAX_FIELDS * VALUES_CHIP_STRIDE);
    int row = (key / VALUES_CHIP_STRIDE) % VALUES_MAX_FIELDS;
    if (set < 0 || set >= VALUES_SET_COUNT)
    {
        return NULL;
    }
    int count = 0;
    const PostFxField *fields = value_sets[set].fields(&count);
    *out_set = &value_sets[set];
    return (row < count) ? &fields[row] : NULL;
}

// Give `params` the catalogue palette at `index`, or no palette when there is none at `index` (PALETTE_NONE: the
// colour levels apply again). The palette colours are not a table setting, so the palette row sets them here.
static void Palette_Apply(PostFxParams *params, int index)
{
    const NamedPalette *palette = StyleCatalogue_GetPalette(index);
    memset(params->palette, 0, sizeof params->palette);
    params->palette_count = palette ? palette->count : 0;
    if (palette)
    {
        memcpy(params->palette, palette->rgb, sizeof palette->rgb);
    }
}

// Query for a number or colour field: the live value of its setting.
static BindingValue Values_Query(int key)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    if (!field)
    {
        return (BindingValue){ .type = BIND_NONE };
    }
    LiveValues values;
    set->read(&values);
    const unsigned char *base = (const unsigned char *)&values;
    if (field->kind == POSTFX_FIELD_COLOUR)
    {
        const float *rgb = (const float *)(base + field->offset);
        ColourRgba colour = {(unsigned char)(rgb[0] * 255.0f + 0.5f), (unsigned char)(rgb[1] * 255.0f + 0.5f),
                             (unsigned char)(rgb[2] * 255.0f + 0.5f), 255};
        char *text = values_colour_text[set - value_sets][(key / VALUES_CHIP_STRIDE) % VALUES_MAX_FIELDS];
        Colour_FormatText(colour, text, VALUES_COLOUR_TEXT);
        return (BindingValue){ .type = BIND_STRING, .as.s = text };
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = *(const float *)(base + field->offset) };
}

// Commit a number or colour field: the live values with that one changed, clamped to the setting's range (the field
// then re-reads the clamped value).
static bool Values_Write(int key, BindingValue value)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    if (!field)
    {
        return false;
    }
    LiveValues values;
    set->read(&values);
    unsigned char *base = (unsigned char *)&values;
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
    set->write(&values);
    return true;
}

// Query for a choice chip's highlight: 1 while its setting has that choice and the choice is in effect (the dither
// type, for example, only while the dither has strength), so a lit chip always means "this is being applied".
static BindingValue Values_QueryChoice(int key)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    int value = -1;
    if (field)
    {
        LiveValues values;
        set->read(&values);
        if (!field->active || field->active(&values))
        {
            value = *(const int *)((const unsigned char *)&values + field->offset);
        }
    }
    return (BindingValue){ .type = BIND_INT, .as.i = (value == key % VALUES_CHIP_STRIDE) ? 1 : 0 };
}

// Give a choice setting the choice that `key` names (set, row and choice packed as for a chip).
static void Values_ApplyChoice(int key)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    if (!field || field->kind != POSTFX_FIELD_CHOICE)
    {
        return;
    }
    LiveValues values;
    set->read(&values);
    *(int *)((unsigned char *)&values + field->offset) = key % VALUES_CHIP_STRIDE;
    // A choice that is not in effect yet switches its effect on, so the pick shows at once (BAYER 4 with no dither sets
    // the dither strength): to what its slider last held, else to the setting's starting value.
    if (field->active && !field->active(&values) && field->switch_key)
    {
        int count = 0;
        const PostFxField *fields = set->fields(&count);
        const PostFxField *control = PostFX_FindField(fields, count, field->switch_key);
        UIElement *slider = control ? Values_FieldElement(set, control->key) : NULL;
        bool remembered = UIElement_IsSlider(slider) && slider->data.textbox.slider.has_remembered;
        float on = remembered ? slider->data.textbox.slider.remembered : (control ? control->on_value : NAN);
        if (control && control->kind == POSTFX_FIELD_NUMBER && isfinite(on))
        {
            *(float *)((unsigned char *)&values + control->offset) = on;
        }
    }
    set->write(&values);
}

// A choice chip was clicked: give its setting that choice (the chip's key arrives through interaction_user_data).
static void Values_HandleChoiceClick(UIElement *chip)
{
    if (chip)
    {
        Values_ApplyChoice((int)(intptr_t)chip->interaction_user_data);
    }
}

// ----------------------------------------------------------------------------------------
// Dropdown previews: every dropdown of the tabs shows what hovering an item would apply
// ----------------------------------------------------------------------------------------
// When a list opens, the whole look is kept (the live style and effects values and their base entries). Each hover
// first puts the kept look back and then applies the hovered item, so previews never build on one another; a pick does
// the same and then keeps the result, and a close without a pick puts the kept look back.

// The look as it was when the open list opened.
typedef struct LookSnapshot
{
    PostFxParams params;
    PostFxEffects effects;
    int base_style;
    int base_effects;
} LookSnapshot;

static LookSnapshot look_snapshot;

// Keep the live look (a list is opening).
static void Look_TakeSnapshot(void)
{
    look_snapshot = (LookSnapshot){PostFX_GetParams(), PostFX_GetEffects(), PostFX_GetBaseStyle(),
                                   PostFX_GetBaseEffects()};
}

// Put the kept look back: the base entries first (setting one replaces the values), then the values themselves, so any
// edits and the "*" edited marks come back as they were.
static void Look_RestoreSnapshot(void)
{
    PostFX_SetStyle(look_snapshot.base_style);
    PostFX_SetParams(&look_snapshot.params);
    PostFX_SetEffectsPreset(look_snapshot.base_effects);
    PostFX_SetEffects(&look_snapshot.effects);
}

// Dropdown on_cancel shared by every list of the tabs: put the kept look back.
static void Look_DropdownCancel(void *user)
{
    (void)user;
    Look_RestoreSnapshot();
}

// The text of choice `index` of the choice row whose row key is `user`.
static const char *Values_ChoiceLabel(int index, void *user)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field((int)(intptr_t)user, &set);
    return (field && index >= 0 && index < field->choice_count) ? field->choices[index].label : "";
}

// A choice list's hover: show the hovered choice (none: the kept look).
static void Values_ChoiceHover(int index, void *user)
{
    Look_RestoreSnapshot();
    if (index >= 0)
    {
        Values_ApplyChoice((int)(intptr_t)user + index);
    }
}

// A choice list's pick: keep that choice.
static void Values_ChoicePick(int index, void *user)
{
    Look_RestoreSnapshot();
    Values_ApplyChoice((int)(intptr_t)user + index);
}

// A choice row's dropdown button was clicked (its row key arrives through interaction_user_data): open its list, the
// current choice lit.
static void Values_HandleChoiceButtonClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int row_key = (int)(intptr_t)button->interaction_user_data;
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(row_key, &set);
    if (!field)
    {
        return;
    }
    LiveValues values;
    set->read(&values);
    Look_TakeSnapshot();
    Dropdown_Open(&(DropdownDesc){.anchor = button,
                                  .host = look_host,
                                  .count = field->choice_count,
                                  .label = Values_ChoiceLabel,
                                  .selected = *(const int *)((const unsigned char *)&values + field->offset),
                                  .on_hover = Values_ChoiceHover,
                                  .on_pick = Values_ChoicePick,
                                  .on_cancel = Look_DropdownCancel,
                                  .user = (void *)(intptr_t)row_key});
}

// Query for a choice row's dropdown button highlight: 1 while its choice is in effect.
static BindingValue Values_QueryChoiceInEffect(int key)
{
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    LiveValues values;
    bool in_effect = false;
    if (field)
    {
        set->read(&values);
        in_effect = !field->active || field->active(&values);
    }
    return (BindingValue){ .type = BIND_INT, .as.i = in_effect ? 1 : 0 };
}

// Forget what every slider of `set` remembered (a new style or preset was picked, so its values start afresh).
static void Values_ForgetRemembered(ValueSetId set_id)
{
    const ValueSet *set = &value_sets[set_id];
    int count = 0;
    const PostFxField *fields = set->fields(&count);
    for (int i = 0; i < count; i++)
    {
        UIElement *slider = (fields[i].kind == POSTFX_FIELD_NUMBER) ? Values_FieldElement(set, fields[i].key) : NULL;
        if (UIElement_IsSlider(slider))
        {
            slider->data.textbox.slider.has_remembered = false;
        }
    }
}

// Acquire a value set's elements from its table: each number field becomes a slider over its range (toggling between
// neutral and its value unless the setting only shapes another's effect) with its display precision (the loader
// attaches bindings with precision 0: whole-number settings keep it, angles show one decimal, the rest two), and each
// choice's chips get their label, click and highlight. A setting the markup has no slot for is skipped quietly.
static void Values_RegisterElements(UIElement *root, ValueSetId set_id)
{
    const ValueSet *set = &value_sets[set_id];
    int count = 0;
    const PostFxField *fields = set->fields(&count);
    char id[48];
    for (int i = 0; i < count && i < VALUES_MAX_FIELDS; i++)
    {
        const PostFxField *field = &fields[i];
        int row_key = ((int)set_id * VALUES_MAX_FIELDS + i) * VALUES_CHIP_STRIDE;
        values_elements[set_id][i] = NULL;
        if (field->kind == POSTFX_FIELD_COLOUR)
        {
            snprintf(id, sizeof id, "%s%s", set->id_prefix, field->key);
            values_elements[set_id][i] = UILoader_FindById(root, id);
        }
        else if (field->kind == POSTFX_FIELD_NUMBER)
        {
            snprintf(id, sizeof id, "%s%s", set->id_prefix, field->key);
            UIElement *box = UILoader_FindById(root, id);
            values_elements[set_id][i] = box;
            if (box && box->data.textbox.binding)
            {
                bool angle = field->maximum == 180.0f && field->minimum == -180.0f; // Degrees (hue, angles)
                box->data.textbox.binding->precision = field->whole ? 0 : (angle ? 1 : 2);
                float neutral = *(const float *)((const unsigned char *)set->neutral + field->offset);
                UIElement_ConfigureSlider(box, (UISlider){.minimum = field->minimum,
                                                          .maximum = field->maximum,
                                                          .whole = field->whole,
                                                          .toggle = isfinite(field->on_value),
                                                          .neutral = neutral,
                                                          .on_value = field->on_value});
            }
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            // A long choice is one dropdown button (id "<prefix><key>"); a short one a row of chips.
            snprintf(id, sizeof id, "%s%s", set->id_prefix, field->key);
            UIElement *button = UILoader_FindById(root, id);
            values_elements[set_id][i] = button;
            values_choice_shown[set_id][i] = -1; // Its text is written on the next refresh
            if (button)
            {
                PanelShared_SetupBoundChip(button, "", Values_HandleChoiceButtonClick, (void *)(intptr_t)row_key,
                                           Values_QueryChoiceInEffect, row_key);
                Dropdown_MarkButton(button);
                continue;
            }
            for (int c = 0; c < field->choice_count && c < VALUES_CHIP_STRIDE; c++)
            {
                snprintf(id, sizeof id, "%s%s_%d", set->id_prefix, field->key, c);
                PanelShared_SetupBoundChip(UILoader_FindById(root, id), field->choices[c].label,
                                           Values_HandleChoiceClick, (void *)(intptr_t)(row_key + c),
                                           Values_QueryChoice, row_key + c);
            }
        }
    }
}

// Dim each number or colour field of `set` whose setting has no effect with the live values (PostFxField.active), so a
// field that looks live always is: the dither scale while there is no dither, the levels while a palette is set.
static void Values_RefreshDimmed(ValueSetId set_id)
{
    const ValueSet *set = &value_sets[set_id];
    int count = 0;
    const PostFxField *fields = set->fields(&count);
    LiveValues values;
    set->read(&values);
    for (int i = 0; i < count && i < VALUES_MAX_FIELDS; i++)
    {
        UIElement *element = values_elements[set_id][i];
        if (!element)
        {
            continue;
        }
        if (fields[i].kind != POSTFX_FIELD_CHOICE)
        {
            element->data.textbox.dimmed = fields[i].active && !fields[i].active(&values);
            continue;
        }
        // A choice dropdown button shows its current choice; its text is rewritten only when that changes.
        int choice = *(const int *)((const unsigned char *)&values + fields[i].offset);
        if (choice != values_choice_shown[set_id][i] && choice >= 0 && choice < fields[i].choice_count)
        {
            PanelShared_SetButtonText(element, fields[i].choices[choice].label);
            values_choice_shown[set_id][i] = choice;
        }
    }
}

// The binding of a number or colour setting of `set` named `key`, or none.
static UIBinding Values_ResolveBinding(ValueSetId set_id, const char *key)
{
    int count = 0;
    const PostFxField *fields = value_sets[set_id].fields(&count);
    const PostFxField *field = PostFX_FindField(fields, count, key);
    if (!field || field->kind == POSTFX_FIELD_CHOICE)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
    int binding_key = ((int)set_id * VALUES_MAX_FIELDS + (int)(field - fields)) * VALUES_CHIP_STRIDE;
    return (UIBinding){
        .kind = UI_BIND_SRC_QUERY,
        .query = Values_Query,
        .query_key = binding_key,
        .value_type = (field->kind == POSTFX_FIELD_COLOUR) ? BIND_STRING : BIND_FLOAT,
        .write = Values_Write,
        .write_key = binding_key,
    };
}

// ----------------------------------------------------------------------------------------
// Palette row: the LOOK tab's < NAME > in the Colours card
// ----------------------------------------------------------------------------------------
// The row steps through NONE and the catalogue's palettes, in file order. What it shows is found from the live colours
// (not remembered), so choosing a style that names a palette shows that palette's name, and edited colours show CUSTOM.

#define PALETTE_NONE (-1)   // The live style has no palette
#define PALETTE_CUSTOM (-2) // Its colours match none of the catalogue's palettes
#define PALETTE_UNSHOWN (-3) // The name has not been written yet

static int palette_shown = PALETTE_UNSHOWN; // What the name button last showed, so it is only rewritten on change

// The catalogue palette the live style has: its index, PALETTE_NONE without a palette, or PALETTE_CUSTOM.
static int Palette_Current(void)
{
    PostFxParams params = PostFX_GetParams();
    if (params.palette_count < 2)
    {
        return PALETTE_NONE;
    }
    for (int i = 0; i < StyleCatalogue_PaletteCount(); i++)
    {
        const NamedPalette *palette = StyleCatalogue_GetPalette(i);
        // The live colours are copies of the catalogue's floats (or a style's, read the same way), so they compare
        // exactly.
        if (palette->count == params.palette_count &&
            !memcmp(palette->rgb, params.palette, (size_t)palette->count * sizeof palette->rgb[0]))
        {
            return i;
        }
    }
    return PALETTE_CUSTOM;
}

// Give the live style the palette at list position `position`: 0 is NONE, 1.. the catalogue's palettes.
static void Palette_SetPosition(int position)
{
    LiveValues values;
    Values_ReadStyle(&values);
    Palette_Apply(&values.params, position - 1);
    Values_WriteStyle(&values);
}

// A < or > button was clicked (its step, +1 or -1, arrives through interaction_user_data): move to the next or
// previous position of NONE, palette 0, palette 1 .. (wrapping). CUSTOM steps as if from NONE.
static void Palette_HandleStepClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int step = (int)(intptr_t)button->interaction_user_data;
    int positions = StyleCatalogue_PaletteCount() + 1; // NONE, then each palette
    int current = Palette_Current();
    int position = (current >= 0) ? current + 1 : 0;
    Palette_SetPosition(((position + step) % positions + positions) % positions); // Wraps both ways
}

// The text of list position `index`: NONE, then each palette's label.
static const char *Palette_ListLabel(int index, void *user)
{
    (void)user;
    const NamedPalette *palette = StyleCatalogue_GetPalette(index - 1);
    return palette ? palette->label : "NONE";
}

// The palette list's hover: show the hovered palette (none: the kept look).
static void Palette_ListHover(int index, void *user)
{
    (void)user;
    Look_RestoreSnapshot();
    if (index >= 0)
    {
        Palette_SetPosition(index);
    }
}

// The palette list's pick: keep that palette.
static void Palette_ListPick(int index, void *user)
{
    (void)user;
    Look_RestoreSnapshot();
    Palette_SetPosition(index);
}

// The name button was clicked: open the list of NONE and the palettes, the current one lit (none for CUSTOM).
static void Palette_HandleNameClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int current = Palette_Current();
    Look_TakeSnapshot();
    Dropdown_Open(&(DropdownDesc){.anchor = button,
                                  .host = look_host,
                                  .count = StyleCatalogue_PaletteCount() + 1,
                                  .label = Palette_ListLabel,
                                  .selected = (current == PALETTE_CUSTOM) ? -1 : current + 1,
                                  .on_hover = Palette_ListHover,
                                  .on_pick = Palette_ListPick,
                                  .on_cancel = Look_DropdownCancel});
}

// Query for the name button's highlight: 1 while the style has a palette (it then replaces the colour levels).
static BindingValue Palette_QueryInEffect(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_INT, .as.i = (PostFX_GetParams().palette_count >= 2) ? 1 : 0 };
}

// Acquire the palette row: the name button opens the list and is lit while a palette is in effect; < and > step.
static void Palette_RegisterElements(UIElement *root)
{
    UIElement *name = UILoader_FindById(root, "style_palette_name");
    PanelShared_SetupBoundChip(name, "NONE", Palette_HandleNameClick, NULL, Palette_QueryInEffect, 0);
    Dropdown_MarkButton(name);
    const char *ids[2] = {"style_palette_prev", "style_palette_next"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *button = UILoader_FindById(root, ids[i]);
        if (button)
        {
            button->on_click = Palette_HandleStepClick;
            button->interaction_user_data = (void *)(intptr_t)(i == 0 ? -1 : 1);
        }
    }
    palette_shown = PALETTE_UNSHOWN;
}

// Write the live palette's name on the name button when it has changed since it was last shown.
static void Palette_RefreshLabel(UIElement *root)
{
    int current = Palette_Current();
    if (current == palette_shown)
    {
        return;
    }
    const char *text = (current == PALETTE_NONE)     ? "NONE"
                       : (current == PALETTE_CUSTOM) ? "CUSTOM"
                                                     : StyleCatalogue_GetPalette(current)->label;
    PanelShared_SetButtonText(UILoader_FindById(root, "style_palette_name"), text);
    palette_shown = current;
}

// ----------------------------------------------------------------------------------------
// Pickers: the STYLES tab
// ----------------------------------------------------------------------------------------
// A picker is one catalogue's dropdown button ("<id prefix>select", between "<id prefix>prev" and "<id prefix>next"),
// its Name field (bound as "<binding>") and its SAVE AS button ("<id prefix>save").
//
// The button shows the BASE entry: the one the live values were last set from (picked, or the start-up choice), with a
// "*" while the values have been edited since; picking it again applies it afresh, dropping the edits (so no separate
// revert or reset button is needed). Hovering an entry of the open list previews it; < and > choose the previous or
// next entry (wrapping).

#define PICKER_NAME_TEXT 64 // Bytes of the typed name (longer than a name may be, so an over-long one is reported)
#define PICKER_LABEL_TEXT (STYLE_LABEL_MAX + 2) // The button's text: the base entry's label and the edited mark
#define PICKER_STEP_KEYS 4                      // A < / > button's key: picker x PICKER_STEP_KEYS + step + 1

// Picker adapters: the style catalogue.
static int Picker_StyleCount(void) { return StyleCatalogue_Count(); }
static const char *Picker_StyleLabel(int index) { return StyleCatalogue_Get(index)->label; }

// Show style `index` without remembering it: its values, and the effects preset it names (as choosing it would).
static void Picker_StylePreview(int index)
{
    const RenderStyle *style = StyleCatalogue_Get(index);
    PostFX_SetStyle(index);
    if (style && style->effects != STYLE_EFFECTS_NONE)
    {
        PostFX_SetEffectsPreset(style->effects - 1);
    }
}

// Save the live style values under `name`; returns the saved style's index, or -1.
static int Picker_StyleSave(const char *name)
{
    PostFxParams params = PostFX_GetParams();
    return StyleCatalogue_Save(name, &params);
}

// Picker adapters: the effects catalogue.
static int Picker_EffectsCount(void) { return EffectsCatalogue_Count(); }
static const char *Picker_EffectsLabel(int index) { return EffectsCatalogue_Get(index)->label; }

// Save the live effects under `name`; returns the saved preset's index, or -1.
static int Picker_EffectsSave(const char *name)
{
    PostFxEffects effects = PostFX_GetEffects();
    return EffectsCatalogue_Save(name, &effects);
}

typedef enum PickerId
{
    PICKER_STYLE = 0,
    PICKER_EFFECTS,
    PICKER_COUNT
} PickerId;

// One picker: its markup ids and the catalogue it shows.
typedef struct Picker
{
    const char *id_prefix;     // "style_" / "effects_" (then select, prev, next, save)
    const char *name_binding;  // "style.save_name" / "fx.save_name"
    int (*count)(void);        // Entries in the catalogue
    const char *(*label)(int); // An entry's text
    int (*base)(void);         // The entry the live values were last set from
    bool (*edited)(void);      // Whether the live values have been edited since
    void (*preview)(int);      // Show an entry without remembering it (a hovered list item)
    void (*choose)(int);       // Apply an entry (its values afresh) and remember it as the chosen one (saved)
    int (*save)(const char *); // Save the live values under a name; the entry's index or -1
} Picker;

static const Picker pickers[PICKER_COUNT] = {
    {"style_", "style.save_name", Picker_StyleCount, Picker_StyleLabel, PostFX_GetBaseStyle, PostFX_StyleEdited,
     Picker_StylePreview, GraphicsSettings_SetRenderStyle, Picker_StyleSave},
    {"effects_", "fx.save_name", Picker_EffectsCount, Picker_EffectsLabel, PostFX_GetBaseEffects, PostFX_EffectsEdited,
     PostFX_SetEffectsPreset, GraphicsSettings_SetEffects, Picker_EffectsSave},
};

static char picker_names[PICKER_COUNT][PICKER_NAME_TEXT]; // Each Name field's text
static UIElement *picker_buttons[PICKER_COUNT];           // Each dropdown button
// What each button last showed (the base entry and whether it was marked edited; -1 = not yet shown), so its text is
// only rewritten when that changes.
static int picker_shown_base[PICKER_COUNT] = {-1, -1};
static bool picker_shown_edited[PICKER_COUNT];

// Choose entry `index` of a picker (saved as the chosen one). The pickers and the value sets are in the same order
// (styles, effects), so the picker names the sliders whose remembered values a new entry makes stale.
static void Picker_Choose(PickerId picker_id, int index)
{
    pickers[picker_id].choose(index);
    Values_ForgetRemembered((ValueSetId)picker_id);
}

// The text of entry `index` in a picker's list (the picker arrives as `user`).
static const char *Picker_ListLabel(int index, void *user)
{
    return pickers[(intptr_t)user].label(index);
}

// A picker list's hover: preview the hovered entry (none: the kept look).
static void Picker_ListHover(int index, void *user)
{
    Look_RestoreSnapshot();
    if (index >= 0)
    {
        pickers[(intptr_t)user].preview(index);
    }
}

// A picker list's pick: choose that entry.
static void Picker_ListPick(int index, void *user)
{
    Look_RestoreSnapshot();
    Picker_Choose((PickerId)(intptr_t)user, index);
}

// A picker's dropdown button was clicked (its picker arrives through interaction_user_data): open the list of its
// catalogue, the base entry lit.
static void Picker_HandleSelectClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    intptr_t picker_id = (intptr_t)button->interaction_user_data;
    const Picker *picker = &pickers[picker_id];
    Look_TakeSnapshot();
    Dropdown_Open(&(DropdownDesc){.anchor = button,
                                  .host = look_host,
                                  .count = picker->count(),
                                  .label = Picker_ListLabel,
                                  .selected = picker->base(),
                                  .on_hover = Picker_ListHover,
                                  .on_pick = Picker_ListPick,
                                  .on_cancel = Look_DropdownCancel,
                                  .user = (void *)picker_id});
}

// A < or > button was clicked (picker x PICKER_STEP_KEYS + step + 1 arrives through interaction_user_data): choose the
// entry before or after the base entry, wrapping.
static void Picker_HandleStepClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    int key = (int)(intptr_t)button->interaction_user_data;
    PickerId picker_id = (PickerId)(key / PICKER_STEP_KEYS);
    int step = key % PICKER_STEP_KEYS - 1;
    int count = pickers[picker_id].count();
    Picker_Choose(picker_id, ((pickers[picker_id].base() + step) % count + count) % count);
}

// Query for a picker button's highlight (key = picker): 1 while its look is in effect (an entry other than OFF, or
// edited values).
static BindingValue Picker_QueryInEffect(int key)
{
    const Picker *picker = &pickers[key];
    bool in_effect = picker->base() != STYLE_INDEX_OFF || picker->edited();
    return (BindingValue){ .type = BIND_INT, .as.i = in_effect ? 1 : 0 };
}

// Write the base entry's label on a picker's button ("SEPIA*" while edited) when the base entry or its edited state
// has changed since it was last shown.
static void Picker_RefreshLabel(PickerId picker_id)
{
    const Picker *picker = &pickers[picker_id];
    int base = picker->base();
    bool edited = picker->edited();
    if (base == picker_shown_base[picker_id] && edited == picker_shown_edited[picker_id])
    {
        return;
    }
    char text[PICKER_LABEL_TEXT];
    snprintf(text, sizeof text, "%s%s", picker->label(base), edited ? "*" : "");
    PanelShared_SetButtonText(picker_buttons[picker_id], text);
    picker_shown_base[picker_id] = base;
    picker_shown_edited[picker_id] = edited;
}

// Query for a Name field (key = its picker): the typed text.
static BindingValue Picker_QueryName(int key)
{
    return (BindingValue){ .type = BIND_STRING, .as.s = picker_names[key] };
}

// Commit a Name field: keep the typed text as it is (it is checked when saved).
static bool Picker_WriteName(int key, BindingValue value)
{
    if (value.type != BIND_STRING || !value.as.s)
    {
        return false;
    }
    snprintf(picker_names[key], sizeof picker_names[key], "%s", value.as.s);
    return true;
}

// SAVE AS was clicked (the button's picker arrives through interaction_user_data): save the live values under the
// typed name (capitals made small, spaces made _), then choose the entry, so its button shows it and it is remembered.
// The World Manager's style chips are re-labelled, as a new style adds a chip. A bad name or a failed save is reported
// in the log and changes nothing.
static void Picker_HandleSaveClick(UIElement *button)
{
    if (!button)
    {
        return;
    }
    PickerId picker_id = (PickerId)(intptr_t)button->interaction_user_data;
    const Picker *picker = &pickers[picker_id];
    char name[PICKER_NAME_TEXT];
    size_t length = 0;
    for (const char *c = picker_names[picker_id]; *c && length + 1 < sizeof name; c++)
    {
        name[length++] = (*c == ' ') ? '_' : (char)tolower((unsigned char)*c);
    }
    name[length] = '\0';

    int index = picker->save(name);
    if (index > STYLE_INDEX_OFF)
    {
        picker->choose(index); // Applied (the values as saved) and remembered
        // A save reloads the whole catalogue (labels and palettes), so every button is rewritten.
        picker_shown_base[PICKER_STYLE] = -1;
        picker_shown_base[PICKER_EFFECTS] = -1;
        palette_shown = PALETTE_UNSHOWN;
        WorldManager_RefreshStyleChips();
    }
}

// The element "<id prefix><part>" of a picker, or NULL (logged).
static UIElement *Picker_Element(UIElement *root, const Picker *picker, const char *part)
{
    char id[32];
    snprintf(id, sizeof id, "%s%s", picker->id_prefix, part);
    return PanelShared_Find(root, "LookEditor", id);
}

// Acquire a picker's elements: its dropdown button, its < and > buttons and its SAVE AS button.
static void Picker_RegisterElements(UIElement *root, PickerId picker_id)
{
    const Picker *picker = &pickers[picker_id];
    picker_buttons[picker_id] = Picker_Element(root, picker, "select");
    PanelShared_SetupBoundChip(picker_buttons[picker_id], "", Picker_HandleSelectClick, (void *)(intptr_t)picker_id,
                               Picker_QueryInEffect, (int)picker_id);
    Dropdown_MarkButton(picker_buttons[picker_id]);
    picker_shown_base[picker_id] = -1; // Its text is written on the next refresh
    const char *step_parts[2] = {"prev", "next"};
    for (int i = 0; i < 2; i++)
    {
        UIElement *step = Picker_Element(root, picker, step_parts[i]);
        if (step)
        {
            step->on_click = Picker_HandleStepClick;
            step->interaction_user_data = (void *)(intptr_t)((int)picker_id * PICKER_STEP_KEYS + (i == 0 ? 0 : 2));
        }
    }
    UIElement *save = Picker_Element(root, picker, "save");
    if (save)
    {
        save->on_click = Picker_HandleSaveClick;
        save->interaction_user_data = (void *)(intptr_t)picker_id;
    }
}

// ----------------------------------------------------------------------------------------
// Public interface (called by the host panel)
// ----------------------------------------------------------------------------------------

UIBinding LookEditor_ResolveBinding(const char *binding_string)
{
    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
    // A picker's Name field ("style.save_name", "fx.save_name") first: it shares the value sets' prefixes.
    for (int p = 0; p < PICKER_COUNT; p++)
    {
        if (!strcmp(binding_string, pickers[p].name_binding))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Picker_QueryName,
                .query_key = p,
                .value_type = BIND_STRING,
                .write = Picker_WriteName,
                .write_key = p,
            };
        }
    }
    // Else a number or colour setting of a value set ("style.<key>", "fx.<key>").
    for (int s = 0; s < VALUES_SET_COUNT; s++)
    {
        size_t prefix_length = strlen(value_sets[s].binding_prefix);
        if (!strncmp(binding_string, value_sets[s].binding_prefix, prefix_length))
        {
            return Values_ResolveBinding((ValueSetId)s, binding_string + prefix_length);
        }
    }
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

void LookEditor_Register(ViewHostSystem *host)
{
    look_host = host;
    if (!host)
    {
        return;
    }
    Picker_RegisterElements(host->root, PICKER_STYLE);
    Picker_RegisterElements(host->root, PICKER_EFFECTS);
    Values_RegisterElements(host->root, VALUES_STYLE);
    Values_RegisterElements(host->root, VALUES_EFFECTS);
    Palette_RegisterElements(host->root);
}

void LookEditor_Refresh(void)
{
    if (look_host)
    {
        Picker_RefreshLabel(PICKER_STYLE);
        Picker_RefreshLabel(PICKER_EFFECTS);
        Palette_RefreshLabel(look_host->root);
        Values_RefreshDimmed(VALUES_STYLE);
        Values_RefreshDimmed(VALUES_EFFECTS);
    }
}

void LookEditor_Reset(void)
{
    look_host = NULL;
    memset(values_elements, 0, sizeof values_elements); // The elements are about to be freed
    memset(picker_buttons, 0, sizeof picker_buttons);
    memset(values_colour_text, 0, sizeof values_colour_text);
    memset(picker_names, 0, sizeof picker_names);
    picker_shown_base[PICKER_STYLE] = -1;
    picker_shown_base[PICKER_EFFECTS] = -1;
    palette_shown = PALETTE_UNSHOWN;
}
