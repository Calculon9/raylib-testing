/**********************************************************************************************
*
BOTTOM PANEL SYSTEM MODULE (implementation)
*
The bottom host (bottom_panel.xml on bottom_panel_viewport): everything about how the world is drawn.
*
STYLES tab: two pickers, one for the render style and one for the effects preset. Each has a chip per
catalogue entry, a Name field and SAVE AS (Picker_* below, one implementation for both).
SETTINGS tab: every setting of the live style (post_process.h). EFFECTS tab: every setting of the live
effects. Both are shown and edited through their settings table (PostFX_Fields / PostFX_EffectsFields)
by one implementation (Values_* below), so the tabs carry no code per setting.
*
What the tabs show is always what is applied: OFF is the neutral values (not a switch that hides
others), a choice chip is lit only while its choice is in effect, and the lit style or preset chip is
the one the values came from, marked "*" while edited (clicking it again drops the edits). Edits show
at once and are not saved until SAVE AS.
*
**********************************************************************************************/
#include "system/ui/bottom_panel_system.h"

#include <ctype.h>  // tolower (saved names)
#include <stdint.h> // intptr_t (chip keys)
#include <stdio.h>  // snprintf (element ids)
#include <string.h>
#include "colour/colour.h"            // Colour_FormatText / Colour_ParseText (colour settings)
#include "system/graphics_settings.h" // The chosen style and effects preset
#include "system/post_process.h"
#include "system/style_catalogue.h"         // The chips, StyleCatalogue_Save / EffectsCatalogue_Save
#include "system/ui/world_manager_system.h" // WorldManager_RefreshStyleChips
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h" // UpdateUISpace
#include "system/viewport_system.h"

static ViewHostSystem *bottom_panel = NULL;

// ----------------------------------------------------------------------------------------
// Value sets: the SETTINGS and EFFECTS tabs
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
} ValueSet;

static const ValueSet value_sets[VALUES_SET_COUNT] = {
    {"style.", "style_", PostFX_Fields, Values_ReadStyle, Values_WriteStyle},
    {"fx.", "fx_", PostFX_EffectsFields, Values_ReadEffects, Values_WriteEffects},
};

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

// A choice chip was clicked: give its setting that choice (the chip's key arrives through interaction_user_data).
static void Values_HandleChoiceClick(UIElement *chip)
{
    if (!chip)
    {
        return;
    }
    int key = (int)(intptr_t)chip->interaction_user_data;
    const ValueSet *set = NULL;
    const PostFxField *field = Values_Field(key, &set);
    if (!field || field->kind != POSTFX_FIELD_CHOICE)
    {
        return;
    }
    LiveValues values;
    set->read(&values);
    *(int *)((unsigned char *)&values + field->offset) = key % VALUES_CHIP_STRIDE;
    set->write(&values);
}

// Acquire a value set's elements from its table: each number field's display precision (the loader attaches bindings
// with precision 0: whole-number settings keep it, angles show one decimal, the rest two) and each choice's chips
// (label, click and highlight). A setting the markup has no slot for is skipped quietly.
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
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            snprintf(id, sizeof id, "%s%s", set->id_prefix, field->key);
            UIElement *box = UILoader_FindById(root, id);
            if (box && box->data.textbox.binding)
            {
                bool angle = field->maximum == 180.0f && field->minimum == -180.0f; // Degrees (hue, angles)
                box->data.textbox.binding->precision = field->whole ? 0 : (angle ? 1 : 2);
            }
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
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
// Pickers: the STYLES tab
// ----------------------------------------------------------------------------------------
// A picker is one catalogue's chips ("<chip prefix><n>", one per possible entry, the unused slots hidden), its Name
// field (bound as "<binding>") and its SAVE AS button. A chip's key is picker x PICKER_STRIDE + entry index.
//
// The lit chip is the BASE entry: the one the live values were last set from (clicked, or the start-up choice). While
// the values have been edited since, its label carries a "*"; clicking it again applies it afresh, dropping the edits
// (so no separate revert or reset button is needed).

#define PICKER_STRIDE 64    // Above either catalogue's maximum
#define PICKER_NAME_TEXT 64 // Bytes of the typed name (longer than a name may be, so an over-long one is reported)
#define PICKER_LABEL_TEXT (STYLE_LABEL_MAX + 2) // A chip's text: its label and the edited mark

// Picker adapters: the style catalogue.
static int Picker_StyleCount(void) { return StyleCatalogue_Count(); }
static const char *Picker_StyleLabel(int index) { return StyleCatalogue_Get(index)->label; }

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
    const char *chip_prefix;  // "style_" / "effects_" (then the slot number)
    const char *name_binding; // "style.save_name" / "fx.save_name"
    const char *save_id;
    int slots;                 // Chip slots in the markup (the catalogue's maximum)
    int (*count)(void);        // Entries in the catalogue
    const char *(*label)(int); // An entry's chip text
    int (*base)(void);         // The entry the live values were last set from
    bool (*edited)(void);      // Whether the live values have been edited since
    void (*choose)(int);       // Apply an entry (its values afresh) and remember it as the chosen one
    int (*save)(const char *); // Save the live values under a name; the entry's index or -1
} Picker;

static const Picker pickers[PICKER_COUNT] = {
    {"style_", "style.save_name", "style_save", STYLE_CATALOGUE_MAX, Picker_StyleCount, Picker_StyleLabel,
     PostFX_GetBaseStyle, PostFX_StyleEdited, GraphicsSettings_SetRenderStyle, Picker_StyleSave},
    {"effects_", "fx.save_name", "effects_save", EFFECTS_CATALOGUE_MAX, Picker_EffectsCount, Picker_EffectsLabel,
     PostFX_GetBaseEffects, PostFX_EffectsEdited, GraphicsSettings_SetEffects, Picker_EffectsSave},
};

static char picker_names[PICKER_COUNT][PICKER_NAME_TEXT]; // Each Name field's text
// What each picker's labels last showed (the base entry and whether it was marked edited; -1 = not yet shown), so the
// labels are only rewritten when that changes.
static int picker_shown_base[PICKER_COUNT] = {-1, -1};
static bool picker_shown_edited[PICKER_COUNT];

// Query for a chip's highlight (key = picker x PICKER_STRIDE + entry): 1 while its entry is the base entry.
static BindingValue Picker_QueryChip(int key)
{
    const Picker *picker = &pickers[key / PICKER_STRIDE];
    return (BindingValue){ .type = BIND_INT, .as.i = (picker->base() == key % PICKER_STRIDE) ? 1 : 0 };
}

// A chip was clicked: apply its entry afresh (the lit one too: that drops the edits) and remember it as the chosen one.
static void Picker_HandleChipClick(UIElement *chip)
{
    if (chip)
    {
        int key = (int)(intptr_t)chip->interaction_user_data;
        pickers[key / PICKER_STRIDE].choose(key % PICKER_STRIDE);
    }
}

// The chip of entry `index` of a picker, or NULL.
static UIElement *Picker_Chip(UIElement *root, const Picker *picker, int index)
{
    char chip_id[24];
    snprintf(chip_id, sizeof chip_id, "%s%d", picker->chip_prefix, index);
    return PanelShared_Find(root, "BottomPanel", chip_id);
}

// Fill one chip slot per catalogue entry (label, click, highlight binding) and hide the rest. Safe to call again when
// the catalogue changes (each chip's binding is replaced); the labels are then refreshed on the next draw.
static void Picker_RegisterChips(UIElement *root, PickerId picker_id)
{
    const Picker *picker = &pickers[picker_id];
    int count = picker->count();
    for (int i = 0; i < picker->slots && i < PICKER_STRIDE; i++)
    {
        UIElement *chip = Picker_Chip(root, picker, i);
        int key = (int)picker_id * PICKER_STRIDE + i;
        if (i < count)
        {
            PanelShared_SetupBoundChip(chip, picker->label(i), Picker_HandleChipClick, (void *)(intptr_t)key,
                                       Picker_QueryChip, key);
        }
        SetEnabledState(chip, i < count);
    }
    picker_shown_base[picker_id] = -1; // The labels were just reset
}

// Show the edited mark on the base entry's chip ("SEPIA*") while its values have been edited: rewrites the labels only
// when the base entry or its edited state has changed since they were last shown.
static void Picker_RefreshLabels(UIElement *root, PickerId picker_id)
{
    const Picker *picker = &pickers[picker_id];
    int base = picker->base();
    bool edited = picker->edited();
    if (base == picker_shown_base[picker_id] && edited == picker_shown_edited[picker_id])
    {
        return;
    }
    int count = picker->count();
    for (int i = 0; i < count && i < picker->slots; i++)
    {
        char text[PICKER_LABEL_TEXT];
        snprintf(text, sizeof text, "%s%s", picker->label(i), (i == base && edited) ? "*" : "");
        PanelShared_SetButtonText(Picker_Chip(root, picker, i), text);
    }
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
// typed name (capitals made small, spaces made _), then choose the entry, so its chip is lit and it is remembered. The
// chips are re-labelled (the World Manager's style chips too), as a new entry adds a chip. A bad name or a failed save
// is reported in the log and changes nothing.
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
        if (bottom_panel)
        {
            // A save reloads the whole catalogue, so both pickers are re-labelled.
            Picker_RegisterChips(bottom_panel->root, PICKER_STYLE);
            Picker_RegisterChips(bottom_panel->root, PICKER_EFFECTS);
            UpdateUISpace(bottom_panel->root, bottom_panel->seed_box); // A shown slot changes the layout
        }
        WorldManager_RefreshStyleChips();
    }
}

// Acquire a picker's elements: its chips and its SAVE AS button.
static void Picker_RegisterElements(UIElement *root, PickerId picker_id)
{
    const Picker *picker = &pickers[picker_id];
    Picker_RegisterChips(root, picker_id);
    UIElement *save = UILoader_FindById(root, picker->save_id);
    if (save)
    {
        save->on_click = Picker_HandleSaveClick;
        save->interaction_user_data = (void *)(intptr_t)picker_id;
    }
}

// ----------------------------------------------------------------------------------------
// Panel
// ----------------------------------------------------------------------------------------

// Resolve a binding name from the markup: a picker's Name field ("style.save_name", "fx.save_name"), else a number or
// colour setting of a value set ("style.<key>", "fx.<key>").
static UIBinding Bottom_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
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
    Picker_RegisterElements(root, PICKER_STYLE);
    Picker_RegisterElements(root, PICKER_EFFECTS);
    Values_RegisterElements(root, VALUES_STYLE);
    Values_RegisterElements(root, VALUES_EFFECTS);
    UpdateUISpace(bottom_panel->root, bottom_panel->seed_box);
}

// Destroy the bottom panel and clear its cached text.
void DestroyBottomPanel(void)
{
    ViewHostSystem *panel = bottom_panel;
    bottom_panel = NULL;
    ViewHostSystem_Destroy(panel);
    memset(values_colour_text, 0, sizeof values_colour_text);
    memset(picker_names, 0, sizeof picker_names);
    picker_shown_base[PICKER_STYLE] = -1;
    picker_shown_base[PICKER_EFFECTS] = -1;
}

// Draw the panel (its fields and chips are bound, so the view host's binding refresh keeps them current).
void DrawBottomPanel(void)
{
    if (bottom_panel)
    {
        Picker_RefreshLabels(bottom_panel->root, PICKER_STYLE);
        Picker_RefreshLabels(bottom_panel->root, PICKER_EFFECTS);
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
