/**********************************************************************************************
*
STYLE CATALOGUE MODULE (implementation)
*
Reads resources/styles.json into fixed arrays of RenderStyle and EffectsPreset values (no heap). Index
0 of each is built in (OFF). The same read/parse/free flow as the tile catalogue; every key of an entry
is validated on its own, and a bad entry is skipped with a warning rather than discarding the file.
Styles and effects presets are both described by a settings table (PostFX_Fields /
PostFX_EffectsFields), so one reader (ReadFields) and one writer (AddFields) serve both.
*
**********************************************************************************************/
#include "system/style_catalogue.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h> // snprintf (palette names)
#include <stdlib.h> // atof (old Bayer dither names)
#include <string.h>
#include "cJSON.h"
#include "colour/colour.h"         // Colour_ParseText / Colour_FormatText (colours)
#include "common/log.h"            // LOG_WARN
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "memory/cmemory.h"        // TryAllocateBytes / Deallocate (the saved file's text)

#define STYLE_SCHEMA_VERSION 1
#define KEY_STYLES "styles"
#define KEY_EFFECTS "effects" // The presets array at the top level, and a style's preset name
#define KEY_PALETTES "palettes"

static RenderStyle s_styles[STYLE_CATALOGUE_MAX];
static int s_style_count = 0;
static EffectsPreset s_effects[EFFECTS_CATALOGUE_MAX];
static int s_effects_count = 0;
static NamedPalette s_palettes[STYLE_CATALOGUE_MAX_PALETTES]; // The file's "palettes" map, in file order
static int s_palette_count = 0;
static bool s_loaded = false;

// The built-in OFF style and OFF effects preset (index 0): no post-processing, every effect off.
static const RenderStyle s_style_off = {.name = "off", .label = "OFF", .params = POSTFX_PARAMS_NEUTRAL};
static const EffectsPreset s_effects_off = {.name = "off", .label = "OFF", .effects = POSTFX_EFFECTS_NEUTRAL};

// The styles used when the file is missing or yields none: today's 16-BIT and 8-BIT looks.
static const RenderStyle s_fallback_styles[] = {
    {.name = "16bit", .label = "16-BIT", .params = POSTFX_PARAMS(3.0f, 8.0f, 0.5f)},
    {.name = "8bit", .label = "8-BIT", .params = POSTFX_PARAMS(5.0f, 4.0f, 0.9f)},
};

// ----------------------------------------------------------------------------------------
// Reading
// ----------------------------------------------------------------------------------------

// Parse the "palettes" map into s_palettes (at most STYLE_CATALOGUE_MAX_PALETTES). Each palette is an array of 2 ..
// POSTFX_PALETTE_MAX colours in any form Colour_ParseText reads; a bad palette (or a name too long to keep) is skipped
// with a warning (a style that names it is then skipped too).
static void ParsePalettes(const cJSON *palettes)
{
    const cJSON *palette = NULL;
    cJSON_ArrayForEach(palette, palettes)
    {
        if (s_palette_count >= STYLE_CATALOGUE_MAX_PALETTES)
        {
            LOG_WARN("%s: more than %d palettes; the rest are ignored\n", STYLE_CATALOGUE_PATH,
                     STYLE_CATALOGUE_MAX_PALETTES);
            break;
        }
        int colours = cJSON_IsArray(palette) ? cJSON_GetArraySize(palette) : 0;
        NamedPalette parsed = {.count = colours};
        bool valid = palette->string && strlen(palette->string) < sizeof parsed.name && colours >= 2 &&
                     colours <= POSTFX_PALETTE_MAX;
        if (valid)
        {
            // Keep a copy of the name (the parsed JSON is deleted after loading) and its upper-case label.
            strcpy(parsed.name, palette->string);
            size_t c = 0;
            for (; parsed.name[c] && c + 1 < sizeof parsed.label; c++)
            {
                parsed.label[c] = (char)toupper((unsigned char)parsed.name[c]);
            }
            parsed.label[c] = '\0';
        }
        for (int i = 0; valid && i < colours; i++)
        {
            const cJSON *text = cJSON_GetArrayItem(palette, i);
            ColourRgba colour = {0};
            valid = cJSON_IsString(text) && Colour_ParseText(text->valuestring, &colour);
            parsed.rgb[i][0] = (float)colour.r / 255.0f;
            parsed.rgb[i][1] = (float)colour.g / 255.0f;
            parsed.rgb[i][2] = (float)colour.b / 255.0f;
        }
        if (valid)
        {
            s_palettes[s_palette_count++] = parsed;
        }
        else
        {
            LOG_WARN("%s: palette '%s' needs a short name and 2 to %d valid colours; skipped\n", STYLE_CATALOGUE_PATH,
                     palette->string ? palette->string : "?", POSTFX_PALETTE_MAX);
        }
    }
}

// True when `name` is a usable name: 1 .. STYLE_NAME_MAX - 1 characters of [a-z0-9_-], not "off" (built in) and not
// "inherit" (the world option).
static bool IsValidName(const char *name)
{
    size_t length = name ? strlen(name) : 0;
    if (length == 0 || length >= STYLE_NAME_MAX || !strcmp(name, "off") || !strcmp(name, "inherit"))
    {
        return false;
    }
    for (size_t i = 0; i < length; i++)
    {
        unsigned char c = (unsigned char)name[i];
        if (!(islower(c) || isdigit(c) || c == '_' || c == '-'))
        {
            return false;
        }
    }
    return true;
}

// Read the "name" and optional "label" of an entry into `name` / `label` (STYLE_NAME_MAX / STYLE_LABEL_MAX bytes). A
// missing label is the name in upper case. False on a bad or duplicate name (`taken` reports a name already loaded) or
// a bad label.
static bool ReadNameAndLabel(const cJSON *entry, int (*taken)(const char *), char *name, char *label)
{
    const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(entry, "name");
    const cJSON *label_item = cJSON_GetObjectItemCaseSensitive(entry, "label");
    if (!cJSON_IsObject(entry) || !cJSON_IsString(name_item) || !IsValidName(name_item->valuestring) ||
        taken(name_item->valuestring) >= 0 ||
        (label_item && (!cJSON_IsString(label_item) || strlen(label_item->valuestring) >= STYLE_LABEL_MAX)))
    {
        return false;
    }
    strcpy(name, name_item->valuestring);
    if (label_item)
    {
        strcpy(label, label_item->valuestring);
        return true;
    }
    size_t i = 0;
    for (; name[i] && i + 1 < STYLE_LABEL_MAX; i++)
    {
        label[i] = (char)toupper((unsigned char)name[i]);
    }
    label[i] = '\0';
    return true;
}

// Read every setting of the table `fields` that `entry` has into the struct at `values`. A missing key keeps the value
// already there; a number is clamped to its range, a choice must be one of its names, and a colour any colour text
// Colour_ParseText reads. False when a key is present with a value of the wrong kind. The caller clamps the struct
// afterwards (whole numbers rounded).
static bool ReadFields(const cJSON *entry, const PostFxField *fields, int field_count, void *values)
{
    unsigned char *base = (unsigned char *)values;
    for (int i = 0; i < field_count; i++)
    {
        const PostFxField *field = &fields[i];
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(entry, field->key);
        if (!item)
        {
            continue;
        }
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble))
            {
                return false;
            }
            *(float *)(base + field->offset) = fminf(fmaxf((float)item->valuedouble, field->minimum), field->maximum);
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            int found = -1;
            for (int c = 0; cJSON_IsString(item) && c < field->choice_count; c++)
            {
                if (!strcmp(item->valuestring, field->choices[c].name))
                {
                    found = c;
                }
            }
            if (found < 0)
            {
                return false;
            }
            *(int *)(base + field->offset) = found;
        }
        else
        {
            ColourRgba colour = {0};
            if (!cJSON_IsString(item) || !Colour_ParseText(item->valuestring, &colour))
            {
                return false;
            }
            float *rgb = (float *)(base + field->offset);
            rgb[0] = (float)colour.r / 255.0f;
            rgb[1] = (float)colour.g / 255.0f;
            rgb[2] = (float)colour.b / 255.0f;
        }
    }
    return true;
}

// Parse one entry of "effects" into *out. False (and the entry is skipped) on a bad name, label or setting.
static bool ParseEffectsPreset(const cJSON *entry, EffectsPreset *out)
{
    EffectsPreset preset = {.effects = POSTFX_EFFECTS_NEUTRAL}; // Every setting the file leaves out is off
    int field_count = 0;
    const PostFxField *fields = PostFX_EffectsFields(&field_count);
    if (!ReadNameAndLabel(entry, EffectsCatalogue_FindByName, preset.name, preset.label) ||
        !ReadFields(entry, fields, field_count, &preset.effects))
    {
        return false;
    }
    PostFX_ClampEffects(&preset.effects);
    *out = preset;
    return true;
}

// Parse one entry of "styles" into *out, looking its "palette" up in the palettes and its "effects" in the presets read
// before it. False (and the entry is skipped) on a bad name, label or setting, or an unknown palette or preset.
static bool ParseStyleEntry(const cJSON *entry, RenderStyle *out)
{
    RenderStyle style = {.params = POSTFX_PARAMS_NEUTRAL}; // Every setting the file leaves out is neutral
    int field_count = 0;
    const PostFxField *fields = PostFX_Fields(&field_count);
    if (!ReadNameAndLabel(entry, StyleCatalogue_FindByName, style.name, style.label) ||
        !ReadFields(entry, fields, field_count, &style.params))
    {
        return false;
    }
    PostFX_ClampParams(&style.params); // Whole-number settings rounded, as the LOOK tab does

    // The old "palette_mode" key ("nearest" / "ramp"), from before one "quantise" setting matched both the levels and
    // the palette: read as the matching quantise choice when the entry has no "quantise" of its own.
    const cJSON *palette_mode = cJSON_GetObjectItemCaseSensitive(entry, "palette_mode");
    if (cJSON_IsString(palette_mode) && !cJSON_GetObjectItemCaseSensitive(entry, "quantise"))
    {
        style.params.quantise =
            !strcmp(palette_mode->valuestring, "ramp") ? POSTFX_QUANTISE_BRIGHTNESS : POSTFX_QUANTISE_COLOUR;
    }

    // Optional palette, by name (how colours are matched to it, quantise, is a setting read above).
    const cJSON *palette_name = cJSON_GetObjectItemCaseSensitive(entry, "palette");
    if (palette_name)
    {
        const NamedPalette *found = NULL;
        for (int i = 0; cJSON_IsString(palette_name) && i < s_palette_count; i++)
        {
            if (!strcmp(s_palettes[i].name, palette_name->valuestring))
            {
                found = &s_palettes[i];
            }
        }
        if (!found)
        {
            return false;
        }
        style.params.palette_count = found->count;
        memcpy(style.params.palette, found->rgb, sizeof found->rgb);
    }

    // Optional effects preset, by name ("off" turns every effect off while the style is chosen).
    const cJSON *effects_name = cJSON_GetObjectItemCaseSensitive(entry, KEY_EFFECTS);
    if (effects_name)
    {
        int preset = cJSON_IsString(effects_name) ? EffectsCatalogue_FindByName(effects_name->valuestring) : -1;
        if (preset < 0)
        {
            return false;
        }
        style.effects = 1 + preset;
    }
    *out = style;
    return true;
}

// Parse one entry of "styles" (ParseStyleEntry), first reading an old "dither_type" of "bayer2" / "bayer4" / "bayer8"
// (from before the grid size was its own setting) as "bayer" with that "dither_matrix", on a copy of the entry.
static bool ParseStyle(const cJSON *entry, RenderStyle *out)
{
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(entry, "dither_type");
    bool legacy = cJSON_IsString(type) && !strncmp(type->valuestring, "bayer", 5) && type->valuestring[5] != '\0';
    cJSON *copy = legacy ? cJSON_Duplicate(entry, true) : NULL;
    if (copy)
    {
        double matrix = atof(type->valuestring + 5);
        cJSON_ReplaceItemInObjectCaseSensitive(copy, "dither_type", cJSON_CreateString("bayer"));
        if (!cJSON_GetObjectItemCaseSensitive(copy, "dither_matrix"))
        {
            cJSON_AddNumberToObject(copy, "dither_matrix", matrix);
        }
    }
    bool parsed = ParseStyleEntry(copy ? copy : entry, out);
    cJSON_Delete(copy); // Safe on NULL
    return parsed;
}

// Read the file's effects presets, then its styles (which may name a preset). Returns how many styles were added.
static int LoadFromFile(void)
{
    char *file_text = FS_ReadFileText(STYLE_CATALOGUE_PATH);
    if (!file_text)
    {
        LOG_WARN("Cannot read %s; using the built-in render styles\n", STYLE_CATALOGUE_PATH);
        return 0;
    }

    int added = 0;
    cJSON *root = cJSON_Parse(file_text);
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    const cJSON *styles = cJSON_GetObjectItemCaseSensitive(root, KEY_STYLES);
    if (!cJSON_IsObject(root) || !cJSON_IsNumber(version) || version->valueint != STYLE_SCHEMA_VERSION ||
        !cJSON_IsArray(styles))
    {
        LOG_WARN("Invalid %s (needs schema_version %d and a styles array); using the built-in render styles\n",
                 STYLE_CATALOGUE_PATH, STYLE_SCHEMA_VERSION);
    }
    else
    {
        // Effects presets first, so a style can name one.
        int position = 0;
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(root, KEY_EFFECTS))
        {
            if (s_effects_count >= EFFECTS_CATALOGUE_MAX)
            {
                LOG_WARN("%s: more than %d effects presets; the rest are ignored\n", STYLE_CATALOGUE_PATH,
                         EFFECTS_CATALOGUE_MAX_FILE_PRESETS);
                break;
            }
            if (ParseEffectsPreset(entry, &s_effects[s_effects_count]))
            {
                s_effects_count++;
            }
            else
            {
                LOG_WARN("%s: effects preset %d is invalid (name, label or a setting); skipped\n",
                         STYLE_CATALOGUE_PATH, position);
            }
            position++;
        }

        ParsePalettes(cJSON_GetObjectItemCaseSensitive(root, KEY_PALETTES));
        position = 0;
        cJSON_ArrayForEach(entry, styles)
        {
            if (added >= STYLE_CATALOGUE_MAX_FILE_STYLES)
            {
                LOG_WARN("%s: more than %d styles; the rest are ignored\n", STYLE_CATALOGUE_PATH,
                         STYLE_CATALOGUE_MAX_FILE_STYLES);
                break;
            }
            if (ParseStyle(entry, &s_styles[s_style_count]))
            {
                s_style_count++;
                added++;
            }
            else
            {
                LOG_WARN("%s: style %d is invalid (name, label, a setting, palette or effects); skipped\n",
                         STYLE_CATALOGUE_PATH, position);
            }
            position++;
        }
    }
    cJSON_Delete(root); // Safe on NULL
    FS_FreeFileText(file_text);
    return added;
}

// Load the catalogue the first time any accessor needs it: OFF, then the file's entries (or the built-in styles).
static void EnsureLoaded(void)
{
    if (s_loaded)
    {
        return;
    }
    s_loaded = true;
    s_styles[0] = s_style_off;
    s_style_count = 1;
    s_effects[0] = s_effects_off;
    s_effects_count = 1;
    s_palette_count = 0; // A reload (after a save) reads the palettes afresh
    if (LoadFromFile() == 0)
    {
        for (size_t i = 0; i < sizeof s_fallback_styles / sizeof s_fallback_styles[0]; i++)
        {
            s_styles[s_style_count++] = s_fallback_styles[i];
        }
    }
}

int StyleCatalogue_Count(void)
{
    EnsureLoaded();
    return s_style_count;
}

const RenderStyle *StyleCatalogue_Get(int index)
{
    EnsureLoaded();
    return (index >= 0 && index < s_style_count) ? &s_styles[index] : NULL;
}

int StyleCatalogue_FindByName(const char *name)
{
    EnsureLoaded();
    for (int i = 0; name && i < s_style_count; i++)
    {
        if (!strcmp(s_styles[i].name, name))
        {
            return i;
        }
    }
    return -1;
}

int StyleCatalogue_PaletteCount(void)
{
    EnsureLoaded();
    return s_palette_count;
}

const NamedPalette *StyleCatalogue_GetPalette(int index)
{
    EnsureLoaded();
    return (index >= 0 && index < s_palette_count) ? &s_palettes[index] : NULL;
}

int EffectsCatalogue_Count(void)
{
    EnsureLoaded();
    return s_effects_count;
}

const EffectsPreset *EffectsCatalogue_Get(int index)
{
    EnsureLoaded();
    return (index >= 0 && index < s_effects_count) ? &s_effects[index] : NULL;
}

int EffectsCatalogue_FindByName(const char *name)
{
    EnsureLoaded();
    for (int i = 0; name && i < s_effects_count; i++)
    {
        if (!strcmp(s_effects[i].name, name))
        {
            return i;
        }
    }
    return -1;
}

// ----------------------------------------------------------------------------------------
// Saving (SAVE AS STYLE, SAVE AS EFFECTS)
// ----------------------------------------------------------------------------------------
// The file is parsed, the entry replaced or added in the parsed tree, and the whole tree written back. cJSON's own
// printer puts every value on its own line (a 16-colour palette would take 18 lines), so the file is written with one
// palette, preset or style per line instead, as it is written by hand.

// The opaque 0..255 colour of an RGB 0..1 triple (rounded to the nearest step).
static ColourRgba ColourFromRgb(const float rgb[3])
{
    return (ColourRgba){(unsigned char)(rgb[0] * 255.0f + 0.5f), (unsigned char)(rgb[1] * 255.0f + 0.5f),
                        (unsigned char)(rgb[2] * 255.0f + 0.5f), 255};
}

// The name of a palette in `palettes` with exactly the colours of `params`, else of a new palette of those colours added
// under `style_name` (style_name_2, _3 .. when that name is taken by other colours). NULL when the palettes are full.
static const char *FindOrAddPalette(cJSON *palettes, const PostFxParams *params, const char *style_name)
{
    cJSON *palette = NULL;
    cJSON_ArrayForEach(palette, palettes)
    {
        bool same = cJSON_IsArray(palette) && cJSON_GetArraySize(palette) == params->palette_count;
        for (int i = 0; same && i < params->palette_count; i++)
        {
            const cJSON *text = cJSON_GetArrayItem(palette, i);
            ColourRgba file_colour = {0};
            ColourRgba colour = ColourFromRgb(params->palette[i]);
            same = cJSON_IsString(text) && Colour_ParseText(text->valuestring, &file_colour) &&
                   file_colour.r == colour.r && file_colour.g == colour.g && file_colour.b == colour.b;
        }
        if (same)
        {
            return palette->string;
        }
    }
    if (cJSON_GetArraySize(palettes) >= STYLE_CATALOGUE_MAX_PALETTES)
    {
        return NULL;
    }
    char key[STYLE_NAME_MAX + 8];
    snprintf(key, sizeof key, "%s", style_name);
    for (int n = 2; cJSON_GetObjectItemCaseSensitive(palettes, key); n++)
    {
        snprintf(key, sizeof key, "%s_%d", style_name, n);
    }
    cJSON *colours = cJSON_AddArrayToObject(palettes, key);
    for (int i = 0; colours && i < params->palette_count; i++)
    {
        char text[16];
        Colour_FormatText(ColourFromRgb(params->palette[i]), text, sizeof text);
        cJSON_AddItemToArray(colours, cJSON_CreateString(text));
    }
    return colours ? colours->string : NULL;
}

// Add to `entry` each setting of the table `fields` whose value in `values` differs from `neutral` (a missing key reads
// as neutral, so the entry stays short).
static void AddFields(cJSON *entry, const PostFxField *fields, int field_count, const void *values, const void *neutral)
{
    for (int i = 0; i < field_count; i++)
    {
        const PostFxField *field = &fields[i];
        const unsigned char *value = (const unsigned char *)values + field->offset;
        size_t size = (field->kind == POSTFX_FIELD_COLOUR)   ? 3 * sizeof(float)
                      : (field->kind == POSTFX_FIELD_CHOICE) ? sizeof(int)
                                                             : sizeof(float);
        if (!memcmp(value, (const unsigned char *)neutral + field->offset, size))
        {
            continue;
        }
        if (field->kind == POSTFX_FIELD_NUMBER)
        {
            // Rounded to 4 decimals, so 0.3 is written as 0.3 rather than the float's 0.30000001192092896.
            cJSON_AddNumberToObject(entry, field->key, (double)roundf(*(const float *)value * 10000.0f) / 10000.0);
        }
        else if (field->kind == POSTFX_FIELD_CHOICE)
        {
            int choice = *(const int *)value;
            if (choice >= 0 && choice < field->choice_count)
            {
                cJSON_AddStringToObject(entry, field->key, field->choices[choice].name);
            }
        }
        else
        {
            char text[16];
            Colour_FormatText(ColourFromRgb((const float *)value), text, sizeof text);
            cJSON_AddStringToObject(entry, field->key, text);
        }
    }
}

// What is being saved: a style (PostFxParams) or an effects preset (PostFxEffects).
typedef enum SaveKind
{
    SAVE_STYLE,
    SAVE_EFFECTS
} SaveKind;

// A file entry for `values` of `kind`: its name, its label (when not NULL), its non-neutral settings and, for a style,
// its palette by name and the effects preset `effects_name` (when not NULL). NULL on failure.
static cJSON *BuildEntry(SaveKind kind, const char *name, const char *label, const char *effects_name, const void *values,
                         cJSON *root)
{
    static const PostFxParams neutral_params = POSTFX_PARAMS_NEUTRAL;
    static const PostFxEffects neutral_effects = POSTFX_EFFECTS_NEUTRAL;
    cJSON *entry = cJSON_CreateObject();
    if (!entry)
    {
        return NULL;
    }
    cJSON_AddStringToObject(entry, "name", name);
    if (label)
    {
        cJSON_AddStringToObject(entry, "label", label);
    }
    int field_count = 0;
    if (kind == SAVE_EFFECTS)
    {
        AddFields(entry, PostFX_EffectsFields(&field_count), field_count, values, &neutral_effects);
        return entry;
    }

    const PostFxParams *params = (const PostFxParams *)values;
    AddFields(entry, PostFX_Fields(&field_count), field_count, params, &neutral_params);
    if (params->palette_count >= 2)
    {
        cJSON *palettes = cJSON_GetObjectItemCaseSensitive(root, KEY_PALETTES);
        if (!cJSON_IsObject(palettes))
        {
            palettes = cJSON_AddObjectToObject(root, KEY_PALETTES);
        }
        const char *palette = palettes ? FindOrAddPalette(palettes, params, name) : NULL;
        if (!palette)
        {
            cJSON_Delete(entry);
            return NULL;
        }
        cJSON_AddStringToObject(entry, "palette", palette);
    }
    if (effects_name)
    {
        cJSON_AddStringToObject(entry, KEY_EFFECTS, effects_name);
    }
    return entry;
}

// Append `text` at out[*length] (a NULL `out` only measures) and grow *length by the characters taken. When `spaced`, a
// space follows each ',' and ':' outside a string, so a one-line value reads {"name": "x", "pixel": 3}.
static void AppendText(char *out, size_t *length, const char *text, bool spaced)
{
    bool in_string = false;
    for (const char *c = text; *c; c++)
    {
        if (out)
        {
            out[*length] = *c;
        }
        (*length)++;
        if (!spaced)
        {
            continue;
        }
        if (in_string)
        {
            if (*c == '\\' && c[1])
            {
                // An escaped character (\" or \\) is copied as it is, so it cannot end the string.
                c++;
                if (out)
                {
                    out[*length] = *c;
                }
                (*length)++;
            }
            else if (*c == '"')
            {
                in_string = false;
            }
        }
        else if (*c == '"')
        {
            in_string = true;
        }
        else if (*c == ',' || *c == ':')
        {
            if (out)
            {
                out[*length] = ' ';
            }
            (*length)++;
        }
    }
}

// Append `item` printed on one line (spaced). False when printing failed.
static bool AppendItem(char *out, size_t *length, const cJSON *item)
{
    char *text = cJSON_PrintUnformatted(item);
    if (!text)
    {
        return false;
    }
    AppendText(out, length, text, true);
    cJSON_free(text);
    return true;
}

// Append the quoted (and escaped) member name `key`, then ": ". False when printing failed.
static bool AppendKey(char *out, size_t *length, const char *key)
{
    cJSON *string = cJSON_CreateString(key);
    bool ok = string && AppendItem(out, length, string);
    cJSON_Delete(string); // Safe on NULL
    AppendText(out, length, ": ", false);
    return ok;
}

// Write the document `root` into `out` (a NULL `out` only measures): each top-level member on its own line, and each
// member of an object or array (a palette, a preset, a style) on its own indented line. Returns the length, or 0 on
// failure.
static size_t WriteCatalogueText(char *out, const cJSON *root)
{
    size_t length = 0;
    bool ok = true;
    AppendText(out, &length, "{\n", false);
    for (const cJSON *member = root->child; ok && member; member = member->next)
    {
        AppendText(out, &length, "  ", false);
        ok = AppendKey(out, &length, member->string);
        bool is_object = cJSON_IsObject(member);
        if (ok && (is_object || cJSON_IsArray(member)) && member->child)
        {
            AppendText(out, &length, is_object ? "{\n" : "[\n", false);
            for (const cJSON *child = member->child; ok && child; child = child->next)
            {
                AppendText(out, &length, "    ", false);
                ok = (!is_object || AppendKey(out, &length, child->string)) && AppendItem(out, &length, child);
                AppendText(out, &length, child->next ? ",\n" : "\n", false);
            }
            AppendText(out, &length, is_object ? "  }" : "  ]", false);
        }
        else if (ok)
        {
            ok = AppendItem(out, &length, member); // A plain value, or an empty object or array
        }
        AppendText(out, &length, member->next ? ",\n" : "\n", false);
    }
    AppendText(out, &length, "}\n", false);
    return ok ? length : 0;
}

// Write the document `root` to the catalogue file. False on failure.
static bool WriteCatalogueFile(const cJSON *root)
{
    size_t length = WriteCatalogueText(NULL, root); // First pass measures, second writes
    char *text = (length > 0) ? TryAllocateBytes(length + 1) : NULL;
    if (!text)
    {
        return false;
    }
    WriteCatalogueText(text, root);
    text[length] = '\0';
    bool written = FS_WriteFileText(STYLE_CATALOGUE_PATH, text);
    Deallocate((void **)&text, length + 1);
    return written;
}

// Save `values` of `kind` to the file under `name`: replace the entry of that name in place (keeping its label and, for
// a style, the effects preset it names) or add one at the end, write the file and reload the catalogue. Returns the
// entry's index, or -1 with a warning.
static int SaveEntry(SaveKind kind, const char *name, const void *values)
{
    EnsureLoaded();
    const char *what = (kind == SAVE_STYLE) ? "Style" : "Effects preset";
    if (!IsValidName(name) || !values)
    {
        LOG_WARN("%s not saved: a name is 1 to %d characters of a-z, 0-9, _ and -, and not off or inherit\n", what,
                 STYLE_NAME_MAX - 1);
        return -1;
    }

    // The file as it is (a missing or invalid file is not replaced: the catalogue would lose the styles it falls back on).
    char *file_text = FS_ReadFileText(STYLE_CATALOGUE_PATH);
    cJSON *root = file_text ? cJSON_Parse(file_text) : NULL;
    FS_FreeFileText(file_text);
    if (!cJSON_IsObject(root) || !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(root, KEY_STYLES)))
    {
        LOG_WARN("%s not saved: %s is missing or invalid\n", what, STYLE_CATALOGUE_PATH);
        cJSON_Delete(root);
        return -1;
    }
    const char *array_key = (kind == SAVE_STYLE) ? KEY_STYLES : KEY_EFFECTS;
    cJSON *entries = cJSON_GetObjectItemCaseSensitive(root, array_key);
    if (!cJSON_IsArray(entries))
    {
        // No presets yet: the array goes before the styles (they may name its presets), after the palettes.
        cJSON_DeleteItemFromObjectCaseSensitive(root, array_key);
        entries = cJSON_CreateArray();
        cJSON *styles = cJSON_GetObjectItemCaseSensitive(root, KEY_STYLES);
        if (entries)
        {
            cJSON_AddItemToObject(root, array_key, entries);
            cJSON_DetachItemViaPointer(root, styles);
            cJSON_AddItemToObject(root, KEY_STYLES, styles); // Keeps the styles last
        }
    }

    // The entry of that name, if the file has one (it is replaced in place, keeping its label and effects).
    int existing = -1;
    const char *label = NULL;
    const char *effects_name = NULL;
    for (int i = 0; entries && existing < 0 && i < cJSON_GetArraySize(entries); i++)
    {
        const cJSON *entry = cJSON_GetArrayItem(entries, i);
        const cJSON *entry_name = cJSON_GetObjectItemCaseSensitive(entry, "name");
        if (cJSON_IsString(entry_name) && !strcmp(entry_name->valuestring, name))
        {
            existing = i;
            const cJSON *entry_label = cJSON_GetObjectItemCaseSensitive(entry, "label");
            const cJSON *entry_effects = cJSON_GetObjectItemCaseSensitive(entry, KEY_EFFECTS);
            label = cJSON_IsString(entry_label) ? entry_label->valuestring : NULL;
            effects_name = cJSON_IsString(entry_effects) ? entry_effects->valuestring : NULL;
        }
    }
    bool full = (kind == SAVE_STYLE) ? s_style_count >= STYLE_CATALOGUE_MAX : s_effects_count >= EFFECTS_CATALOGUE_MAX;
    if (existing < 0 && full)
    {
        LOG_WARN("%s not saved: the catalogue is full\n", what);
        cJSON_Delete(root);
        return -1;
    }

    cJSON *entry = entries ? BuildEntry(kind, name, label, effects_name, values, root) : NULL;
    bool placed = entry && ((existing >= 0) ? cJSON_ReplaceItemInArray(entries, existing, entry)
                                            : cJSON_AddItemToArray(entries, entry));
    if (!placed)
    {
        cJSON_Delete(entry); // Safe on NULL; not owned by the tree when placing failed
    }
    bool written = placed && WriteCatalogueFile(root);
    cJSON_Delete(root);
    if (!written)
    {
        LOG_WARN("%s not saved: cannot write %s (or its palettes are full)\n", what, STYLE_CATALOGUE_PATH);
        return -1;
    }

    // Reload, so the catalogue holds the entry exactly as the file now reads (the other entries keep their indices).
    s_loaded = false;
    EnsureLoaded();
    LOG_INFO("%s '%s' %s in %s\n", what, name, (existing >= 0) ? "replaced" : "saved", STYLE_CATALOGUE_PATH);
    return (kind == SAVE_STYLE) ? StyleCatalogue_FindByName(name) : EffectsCatalogue_FindByName(name);
}

int StyleCatalogue_Save(const char *name, const PostFxParams *params)
{
    return SaveEntry(SAVE_STYLE, name, params);
}

int EffectsCatalogue_Save(const char *name, const PostFxEffects *effects)
{
    return SaveEntry(SAVE_EFFECTS, name, effects);
}
