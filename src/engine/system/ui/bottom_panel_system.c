/**********************************************************************************************
*
BOTTOM PANEL SYSTEM MODULE (implementation)
*
The bottom host (bottom_panel.xml on bottom_panel_viewport): everything about how the world is drawn.
*
STYLES tab: picks a style of the style catalogue (one chip per style), saves the live values as a
style of styles.json (StyleCatalogue_Save) or reverts to the chosen style. SETTINGS tab: shows and
edits every setting of the live style (post_process.h) through the settings table
(PostFX_Fields), so the tab carries no code per setting. Editing a value makes a custom look (no style
chip is then highlighted) and turns the pass on, so it shows at once.
*
EFFECTS tab: the effects that apply on top of any style (system/graphics_settings.h, saved in
settings.json): each card's ON chip and its tuning values, through two small tables (StyleTab_*
above, Effects_* below).
*
**********************************************************************************************/
#include "system/ui/bottom_panel_system.h"

#include <ctype.h>  // tolower (style names)
#include <math.h>   // isfinite, lroundf
#include <stdint.h> // intptr_t (chip keys)
#include <stdio.h>  // snprintf (element ids)
#include <string.h>
#include "colour/colour.h"            // Colour_FormatText / Colour_ParseText (colour settings)
#include "system/graphics_settings.h" // The chosen style and the effects
#include "system/post_process.h"
#include "system/style_catalogue.h"         // The style chips, StyleCatalogue_Save
#include "system/ui/world_manager_system.h" // WorldManager_RefreshStyleChips
#include "system/ui/panel_shared.h"
#include "system/ui/ui_loader.h"
#include "system/view_host_system.h"
#include "system/systems.h"
#include "system/ui_system.h" // UpdateUISpace
#include "system/viewport_system.h"

static ViewHostSystem *bottom_panel = NULL;

// ----------------------------------------------------------------------------------------
// STYLES tab (pick, SAVE AS STYLE, REVERT)
// ----------------------------------------------------------------------------------------

// The style chip slots in the markup (style_0 .. style_24): one per possible catalogue entry. Slot i applies style i;
// style_chip_index[i] == i is its click user data.
#define STYLE_CHIP_COUNT STYLE_CATALOGUE_MAX
#define STYLE_NAME_TEXT 64 // Bytes of the typed name (longer than a style name, so an over-long one is reported)

static int style_chip_index[STYLE_CHIP_COUNT];
static char style_save_name[STYLE_NAME_TEXT]; // The Name field's text

// Query for a style chip's highlight (the key is its catalogue index): 1 while it is the live style, which the binding
// refresh shows as ACTIVE, else 0 (INACTIVE).
static BindingValue StyleTab_QueryStyleChip(int key)
{
    return (BindingValue){ .type = BIND_INT, .as.i = ((int)PostFX_GetStyle() == key) ? 1 : 0 };
}

// A style chip was clicked: apply the style it carries (OFF turns the pass off) and remember it as the start-up style.
static void StyleTab_HandleStyleChipClick(UIElement *chip)
{
    if (chip && chip->interaction_user_data)
    {
        GraphicsSettings_SetRenderStyle(*(const int *)chip->interaction_user_data);
    }
}

// Fill one chip slot per catalogue style (label, click, highlight binding) and hide the rest. Safe to call again when
// the catalogue changes (each chip's binding is replaced).
static void StyleTab_RegisterStyleChips(UIElement *root)
{
    int style_count = StyleCatalogue_Count();
    for (int i = 0; i < STYLE_CHIP_COUNT; i++)
    {
        char chip_id[16];
        snprintf(chip_id, sizeof chip_id, "style_%d", i);
        UIElement *chip = PanelShared_Find(root, "BottomPanel", chip_id);
        style_chip_index[i] = i;
        if (i < style_count)
        {
            PanelShared_SetupBoundChip(chip, StyleCatalogue_Get(i)->label, StyleTab_HandleStyleChipClick,
                                       &style_chip_index[i], StyleTab_QueryStyleChip, i);
        }
        SetEnabledState(chip, i < style_count);
    }
}

// Query for the Name field: the typed text.
static BindingValue StyleTab_QuerySaveName(int key)
{
    (void)key;
    return (BindingValue){ .type = BIND_STRING, .as.s = style_save_name };
}

// Commit the Name field: keep the typed text as it is (it is checked when saved).
static bool StyleTab_WriteSaveName(int key, BindingValue value)
{
    (void)key;
    if (value.type != BIND_STRING || !value.as.s)
    {
        return false;
    }
    snprintf(style_save_name, sizeof style_save_name, "%s", value.as.s);
    return true;
}

// SAVE AS STYLE was clicked: save the live values as the style named in the Name field (capitals made small, spaces
// made _), then choose it, so its chip is highlighted and it is the start-up style. The style chips here and in the
// World Manager are re-labelled, as a new style adds a chip. A bad name or a failed save is reported in the log and
// changes nothing.
static void StyleTab_HandleSaveClick(UIElement *button)
{
    (void)button;
    char name[STYLE_NAME_TEXT];
    size_t length = 0;
    for (const char *c = style_save_name; *c && length + 1 < sizeof name; c++)
    {
        name[length++] = (*c == ' ') ? '_' : (char)tolower((unsigned char)*c);
    }
    name[length] = '\0';

    PostFxParams params = PostFX_GetParams();
    int index = StyleCatalogue_Save(name, &params);
    if (index > STYLE_INDEX_OFF)
    {
        GraphicsSettings_SetRenderStyle(index); // Applied (the values as saved) and remembered
        if (bottom_panel)
        {
            StyleTab_RegisterStyleChips(bottom_panel->root);
            UpdateUISpace(bottom_panel->root, bottom_panel->seed_box); // A shown slot changes the layout
        }
        WorldManager_RefreshStyleChips();
    }
}

// REVERT was clicked: apply the chosen style again (the last style chip clicked, or the start-up style), dropping the
// edits made since.
static void StyleTab_HandleRevertClick(UIElement *button)
{
    (void)button;
    GraphicsSettings_SetRenderStyle(GraphicsSettings_Get()->render_style);
}

// ----------------------------------------------------------------------------------------
// SETTINGS tab: the live style's values
// ----------------------------------------------------------------------------------------
// A number or colour setting is a field bound as "style.<key>" (its binding key is its settings-table row). A choice
// is a row of chip slots with ids "style_<key>_<n>", labelled and wired here (each chip's key is its row x
// STYLE_SETTING_CHIP_STRIDE + the choice).

#define STYLE_SETTING_CHIP_STRIDE 16 // Above any setting's choice count
#define STYLE_COLOUR_TEXT 16         // Bytes of a colour field's text ("#RRGGBB" and the terminator)
#define STYLE_MAX_FIELDS 64          // Above the settings table's length

static char style_colour_text[STYLE_MAX_FIELDS][STYLE_COLOUR_TEXT]; // Colour field text (the binding copies it at once)

// The settings table row at `index`, or NULL.
static const PostFxField *StyleTab_Field(int index)
{
    int count = 0;
    const PostFxField *fields = PostFX_Fields(&count);
    return (index >= 0 && index < count && index < STYLE_MAX_FIELDS) ? &fields[index] : NULL;
}

// Query for a number or colour setting of the live style (`key` = its table row).
static BindingValue StyleTab_Query(int key)
{
    const PostFxField *field = StyleTab_Field(key);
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
        Colour_FormatText(colour, style_colour_text[key], STYLE_COLOUR_TEXT);
        return (BindingValue){ .type = BIND_STRING, .as.s = style_colour_text[key] };
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = *(const float *)(base + field->offset) };
}

// Commit a number or colour setting: the live style with that value, clamped to the setting's range (the field then
// re-reads the clamped value). Editing also turns the pass on, so the change shows at once.
static bool StyleTab_Write(int key, BindingValue value)
{
    const PostFxField *field = StyleTab_Field(key);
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
static BindingValue StyleTab_QueryChoice(int key)
{
    const PostFxField *field = StyleTab_Field(key / STYLE_SETTING_CHIP_STRIDE);
    PostFxParams params = PostFX_GetParams();
    int value = field ? *(const int *)((const unsigned char *)&params + field->offset) : -1;
    return (BindingValue){ .type = BIND_INT, .as.i = (value == key % STYLE_SETTING_CHIP_STRIDE) ? 1 : 0 };
}

// A choice chip was clicked: give its setting that choice (the chip's key arrives through interaction_user_data).
static void StyleTab_HandleChoiceClick(UIElement *chip)
{
    if (!chip)
    {
        return;
    }
    int key = (int)(intptr_t)chip->interaction_user_data;
    const PostFxField *field = StyleTab_Field(key / STYLE_SETTING_CHIP_STRIDE);
    if (!field || field->kind != POSTFX_FIELD_CHOICE)
    {
        return;
    }
    PostFxParams params = PostFX_GetParams();
    *(int *)((unsigned char *)&params + field->offset) = key % STYLE_SETTING_CHIP_STRIDE;
    PostFX_SetParams(&params);
    PostFX_SetEnabled(true);
}

// Acquire the STYLES tab's elements (style chips, SAVE AS STYLE, REVERT), then the SETTINGS tab's from the settings table:
// each number field's display precision (the loader attaches bindings with precision 0: whole-number settings keep
// it, angles show one decimal, the rest two) and each choice's chips (label, click and highlight). A setting the markup
// has no slot for is skipped quietly.
static void StyleTab_RegisterElements(UIElement *root)
{
    StyleTab_RegisterStyleChips(root);
    UIElement *save = UILoader_FindById(root, "style_save");
    UIElement *revert = UILoader_FindById(root, "style_revert");
    if (save)
    {
        save->on_click = StyleTab_HandleSaveClick;
    }
    if (revert)
    {
        revert->on_click = StyleTab_HandleRevertClick;
    }

    int count = 0;
    const PostFxField *fields = PostFX_Fields(&count);
    char id[48];
    for (int i = 0; i < count && i < STYLE_MAX_FIELDS; i++)
    {
        const PostFxField *field = &fields[i];
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            snprintf(id, sizeof id, "style_%s", field->key);
            UIElement *box = UILoader_FindById(root, id);
            if (box && box->data.textbox.binding)
            {
                bool angle = field->maximum >= 90.0f && field->minimum <= -90.0f;
                box->data.textbox.binding->precision = field->whole ? 0 : (angle ? 1 : 2);
            }
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            for (int c = 0; c < field->choice_count && c < STYLE_SETTING_CHIP_STRIDE; c++)
            {
                snprintf(id, sizeof id, "style_%s_%d", field->key, c);
                int key = (i * STYLE_SETTING_CHIP_STRIDE) + c;
                PanelShared_SetupBoundChip(UILoader_FindById(root, id), field->choices[c].label,
                                           StyleTab_HandleChoiceClick, (void *)(intptr_t)key, StyleTab_QueryChoice,
                                           key);
            }
        }
    }
}

// ----------------------------------------------------------------------------------------
// EFFECTS tab
// ----------------------------------------------------------------------------------------
// Each effect card has an ON chip (id fx_<name>, binding fx.<name>) and number fields (id fx_<value>, binding
// fx.<value>), all read and written through the graphics settings, whose setters clamp, apply and save.

// The effects with an ON chip. The CRT effects come first, in GraphicsCrtPart order, so their index is the part.
typedef enum EffectToggle
{
    FX_ON_CURVE = GRAPHICS_CRT_CURVE,
    FX_ON_SCANLINES = GRAPHICS_CRT_SCANLINES,
    FX_ON_GRILLE = GRAPHICS_CRT_GRILLE,
    FX_ON_VIGNETTE = GRAPHICS_CRT_VIGNETTE,
    FX_ON_CEL = GRAPHICS_CRT_PART_COUNT,
    FX_ON_BLOOM,
    FX_ON_CUSTOM,
    FX_ON_COUNT
} EffectToggle;

// Each toggle's name (chip id fx_<name>, binding fx.<name>), indexed by EffectToggle.
static const char *const effect_toggle_names[FX_ON_COUNT] = {"curve", "scanlines", "grille", "vignette",
                                                            "cel",   "bloom",     "custom"};

// The tuned values of the effects.
typedef enum EffectValue
{
    FX_CURVE_STRENGTH,
    FX_SCANLINE_STRENGTH,
    FX_SCANLINE_SPACING,
    FX_GRILLE_STRENGTH,
    FX_GRILLE_WIDTH,
    FX_VIGNETTE_STRENGTH,
    FX_CEL_BANDS,
    FX_BLOOM_STRENGTH,
    FX_BLOOM_SIZE,
    FX_CUSTOM_P1, // .. FX_CUSTOM_P1 + GRAPHICS_CUSTOM_PARAMS - 1
    FX_VALUE_COUNT = FX_CUSTOM_P1 + GRAPHICS_CUSTOM_PARAMS
} EffectValue;

// Each value's name (field id fx_<name>, binding fx.<name>) and whether it is a whole number (an integer field),
// indexed by EffectValue.
static const struct
{
    const char *name;
    bool whole;
} effect_values[FX_VALUE_COUNT] = {
    {"curve_strength", false},    {"scanline_strength", false}, {"scanline_spacing", true},
    {"grille_strength", false},   {"grille_width", true},       {"vignette_strength", false},
    {"cel_bands", true},          {"bloom_strength", false},    {"bloom_size", true},
    {"custom_p1", false},         {"custom_p2", false},         {"custom_p3", false},
    {"custom_p4", false},
};

// True while effect `toggle` is on.
static bool Effects_IsOn(EffectToggle toggle)
{
    const GraphicsSettings *settings = GraphicsSettings_Get();
    switch (toggle)
    {
    case FX_ON_CEL: return settings->cel;
    case FX_ON_BLOOM: return settings->bloom;
    case FX_ON_CUSTOM: return settings->custom;
    default: return (toggle >= 0 && toggle < GRAPHICS_CRT_PART_COUNT) && settings->crt[toggle];
    }
}

// Query for an ON chip's highlight (key = its EffectToggle): 1 while the effect is on.
static BindingValue Effects_QueryToggle(int key)
{
    return (BindingValue){ .type = BIND_INT, .as.i = Effects_IsOn((EffectToggle)key) ? 1 : 0 };
}

// An ON chip was clicked: flip its effect (the chip's EffectToggle arrives through interaction_user_data).
static void Effects_HandleToggleClick(UIElement *chip)
{
    if (!chip)
    {
        return;
    }
    EffectToggle toggle = (EffectToggle)(intptr_t)chip->interaction_user_data;
    bool on = !Effects_IsOn(toggle);
    switch (toggle)
    {
    case FX_ON_CEL: GraphicsSettings_SetCel(on); break;
    case FX_ON_BLOOM: GraphicsSettings_SetBloom(on); break;
    case FX_ON_CUSTOM: GraphicsSettings_SetCustom(on); break;
    default: GraphicsSettings_SetCrtPart((GraphicsCrtPart)toggle, on); break;
    }
}

// The current value of `value`.
static float Effects_GetValue(EffectValue value)
{
    const GraphicsSettings *settings = GraphicsSettings_Get();
    switch (value)
    {
    case FX_CURVE_STRENGTH: return settings->crt_strength[GRAPHICS_CRT_CURVE];
    case FX_SCANLINE_STRENGTH: return settings->crt_strength[GRAPHICS_CRT_SCANLINES];
    case FX_SCANLINE_SPACING: return (float)settings->scanline_spacing;
    case FX_GRILLE_STRENGTH: return settings->crt_strength[GRAPHICS_CRT_GRILLE];
    case FX_GRILLE_WIDTH: return (float)settings->grille_width;
    case FX_VIGNETTE_STRENGTH: return settings->crt_strength[GRAPHICS_CRT_VIGNETTE];
    case FX_CEL_BANDS: return (float)settings->cel_bands;
    case FX_BLOOM_STRENGTH: return settings->bloom_strength;
    case FX_BLOOM_SIZE: return (float)settings->bloom_size;
    default: return settings->custom_params[value - FX_CUSTOM_P1];
    }
}

// Set `value` through its graphics setting (which clamps, applies and saves it).
static void Effects_SetValue(EffectValue value, float number)
{
    int whole = (int)lroundf(number);
    switch (value)
    {
    case FX_CURVE_STRENGTH: GraphicsSettings_SetCrtStrength(GRAPHICS_CRT_CURVE, number); break;
    case FX_SCANLINE_STRENGTH: GraphicsSettings_SetCrtStrength(GRAPHICS_CRT_SCANLINES, number); break;
    case FX_SCANLINE_SPACING: GraphicsSettings_SetScanlineSpacing(whole); break;
    case FX_GRILLE_STRENGTH: GraphicsSettings_SetCrtStrength(GRAPHICS_CRT_GRILLE, number); break;
    case FX_GRILLE_WIDTH: GraphicsSettings_SetGrilleWidth(whole); break;
    case FX_VIGNETTE_STRENGTH: GraphicsSettings_SetCrtStrength(GRAPHICS_CRT_VIGNETTE, number); break;
    case FX_CEL_BANDS: GraphicsSettings_SetCelBands(whole); break;
    case FX_BLOOM_STRENGTH: GraphicsSettings_SetBloomStrength(number); break;
    case FX_BLOOM_SIZE: GraphicsSettings_SetBloomSize(whole); break;
    default: GraphicsSettings_SetCustomParam(value - FX_CUSTOM_P1, number); break;
    }
}

// Query for a value field (key = its EffectValue): a whole number for an integer field, else a float.
static BindingValue Effects_QueryValue(int key)
{
    float number = Effects_GetValue((EffectValue)key);
    if (effect_values[key].whole)
    {
        return (BindingValue){ .type = BIND_INT, .as.i = (int)lroundf(number) };
    }
    return (BindingValue){ .type = BIND_FLOAT, .as.f = number };
}

// Commit a value field. A non-number reverts the field; a number is clamped by its setter and the field re-reads it.
static bool Effects_WriteValue(int key, BindingValue value)
{
    float number = (value.type == BIND_INT) ? (float)value.as.i : (value.type == BIND_FLOAT) ? value.as.f : NAN;
    if (!isfinite(number))
    {
        return false; // Reject: the field reverts.
    }
    Effects_SetValue((EffectValue)key, number);
    return true;
}

// Acquire the EFFECTS tab's elements: wire each ON chip's click and give each decimal field two decimals.
static void Effects_RegisterElements(UIElement *root)
{
    char id[32];
    for (int i = 0; i < FX_ON_COUNT; i++)
    {
        snprintf(id, sizeof id, "fx_%s", effect_toggle_names[i]);
        UIElement *chip = UILoader_FindById(root, id);
        if (chip)
        {
            chip->on_click = Effects_HandleToggleClick;
            chip->interaction_user_data = (void *)(intptr_t)i;
        }
    }
    for (int i = 0; i < FX_VALUE_COUNT; i++)
    {
        snprintf(id, sizeof id, "fx_%s", effect_values[i].name);
        UIElement *box = UILoader_FindById(root, id);
        if (box && box->data.textbox.binding && !effect_values[i].whole)
        {
            box->data.textbox.binding->precision = 2;
        }
    }
}

// The binding of "fx.<name>": an ON chip's highlight or a value field, or none.
static UIBinding Effects_ResolveBinding(const char *name)
{
    for (int i = 0; i < FX_ON_COUNT; i++)
    {
        if (!strcmp(name, effect_toggle_names[i]))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY, .query = Effects_QueryToggle, .query_key = i, .value_type = BIND_INT};
        }
    }
    for (int i = 0; i < FX_VALUE_COUNT; i++)
    {
        if (!strcmp(name, effect_values[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Effects_QueryValue,
                .query_key = i,
                .value_type = effect_values[i].whole ? BIND_INT : BIND_FLOAT,
                .write = Effects_WriteValue,
                .write_key = i,
            };
        }
    }
    return (UIBinding){ .kind = UI_BIND_SRC_NONE };
}

// ----------------------------------------------------------------------------------------
// Panel
// ----------------------------------------------------------------------------------------

// Resolve a binding name from the markup: "style.save_name" (the STYLES tab's Name field), "style.<key>" (a number or
// colour setting of the settings table) or "fx.<name>" (the EFFECTS tab).
static UIBinding Bottom_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)ctx;
    const char style_prefix[] = "style.";
    const char effects_prefix[] = "fx.";
    if (!binding_string)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
    if (!strncmp(binding_string, effects_prefix, sizeof effects_prefix - 1))
    {
        return Effects_ResolveBinding(binding_string + sizeof effects_prefix - 1);
    }
    if (!strcmp(binding_string, "style.save_name"))
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = StyleTab_QuerySaveName,
            .value_type = BIND_STRING,
            .write = StyleTab_WriteSaveName,
        };
    }
    const PostFxField *field = !strncmp(binding_string, style_prefix, sizeof style_prefix - 1)
                                   ? PostFX_FindField(binding_string + sizeof style_prefix - 1)
                                   : NULL;
    if (!field || field->kind == POSTFX_FIELD_CHOICE)
    {
        return (UIBinding){ .kind = UI_BIND_SRC_NONE };
    }
    int count = 0;
    int index = (int)(field - PostFX_Fields(&count));
    return (UIBinding){
        .kind = UI_BIND_SRC_QUERY,
        .query = StyleTab_Query,
        .query_key = index,
        .value_type = (field->kind == POSTFX_FIELD_COLOUR) ? BIND_STRING : BIND_FLOAT,
        .write = StyleTab_Write,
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
    StyleTab_RegisterElements(root);
    Effects_RegisterElements(root);
    UpdateUISpace(bottom_panel->root, bottom_panel->seed_box);
}

// Destroy the bottom panel and clear its cached text.
void DestroyBottomPanel(void)
{
    ViewHostSystem *panel = bottom_panel;
    bottom_panel = NULL;
    ViewHostSystem_Destroy(panel);
    memset(style_colour_text, 0, sizeof style_colour_text);
    style_save_name[0] = '\0';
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
