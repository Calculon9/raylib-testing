/**********************************************************************************************
*
STYLE CATALOGUE MODULE (implementation)
*
Reads resources/styles.json into a fixed array of RenderStyle values (no heap: at most
STYLE_CATALOGUE_MAX entries of a few dozen bytes). Index 0 is the built-in OFF style. The same
read/parse/free flow as the tile catalogue; every key of an entry is validated on its own, and a
bad entry is skipped with a warning rather than discarding the file.
*
**********************************************************************************************/
#include "system/style_catalogue.h"

#include <ctype.h>
#include <math.h>
#include <string.h>
#include "cJSON.h"
#include "colour/colour.h"         // Colour_ParseText (palette colours)
#include "common/log.h"            // LOG_WARN
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText / FS_WriteFileText
#include "memory/cmemory.h"        // TryAllocateBytes / Deallocate (the saved file's text)
#include <stdio.h>                 // snprintf (palette names)

#define STYLE_SCHEMA_VERSION 1

static RenderStyle s_styles[STYLE_CATALOGUE_MAX];
static int s_style_count = 0;
static bool s_loaded = false;

// The built-in OFF style (index 0): no post-processing; its parameters are never sent to the shader.
static const RenderStyle s_style_off = {.name = "off", .label = "OFF", .params = POSTFX_PARAMS_NEUTRAL};

// The styles used when the file is missing or yields none: today's 16-BIT and 8-BIT looks.
static const RenderStyle s_fallback_styles[] = {
    {.name = "16bit", .label = "16-BIT", .params = POSTFX_PARAMS(3.0f, 8.0f, 0.5f)},
    {.name = "8bit", .label = "8-BIT", .params = POSTFX_PARAMS(5.0f, 4.0f, 0.9f)},
};

// A named palette from the file's "palettes" map, held only while the file is parsed.
typedef struct NamedPalette
{
    const char *name; // Points into the parsed JSON (valid until it is deleted)
    int count;
    float rgb[POSTFX_PALETTE_MAX][3];
} NamedPalette;

// Parse the "palettes" map into `out` (at most STYLE_CATALOGUE_MAX_PALETTES). Each palette is an array of 2 ..
// POSTFX_PALETTE_MAX colours in any form Colour_ParseText reads; a bad palette is skipped with a warning (a style that
// names it is then skipped too). Returns how many were read.
static int ParsePalettes(const cJSON *palettes, NamedPalette *out)
{
    int count = 0;
    const cJSON *palette = NULL;
    cJSON_ArrayForEach(palette, palettes)
    {
        if (count >= STYLE_CATALOGUE_MAX_PALETTES)
        {
            LOG_WARN("%s: more than %d palettes; the rest are ignored\n", STYLE_CATALOGUE_PATH,
                     STYLE_CATALOGUE_MAX_PALETTES);
            break;
        }
        int colours = cJSON_IsArray(palette) ? cJSON_GetArraySize(palette) : 0;
        bool valid = palette->string && colours >= 2 && colours <= POSTFX_PALETTE_MAX;
        NamedPalette parsed = {.name = palette->string, .count = colours};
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
            out[count++] = parsed;
        }
        else
        {
            LOG_WARN("%s: palette '%s' needs 2 to %d valid colours; skipped\n", STYLE_CATALOGUE_PATH,
                     palette->string ? palette->string : "?", POSTFX_PALETTE_MAX);
        }
    }
    return count;
}

// True when `name` is a usable style name: 1 .. STYLE_NAME_MAX - 1 characters of [a-z0-9_-], not "off" (built in) and
// not "inherit" (the world option).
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

// True when `name` is a usable style name (IsValidName) that is not already in the catalogue.
static bool IsValidNewName(const char *name)
{
    if (!IsValidName(name))
    {
        return false;
    }
    for (int i = 0; i < s_style_count; i++)
    {
        if (!strcmp(s_styles[i].name, name))
        {
            return false; // Duplicate
        }
    }
    return true;
}

// Read an optional number member into *out, kept within [minimum, maximum]. Absent keeps *out; present but not a
// finite number returns false.
static bool ReadOptionalNumber(const cJSON *object, const char *key, float minimum, float maximum, float *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!item)
    {
        return true;
    }
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble))
    {
        return false;
    }
    *out = fminf(fmaxf((float)item->valuedouble, minimum), maximum);
    return true;
}

// Read every setting of the settings table that `entry` has into `params` (PostFX_Fields). A missing key keeps the
// value already there; a number is clamped to its range (whole numbers rounded), a choice must be one of its names, and
// a colour any colour text Colour_ParseText reads. False when a key is present with a value of the wrong kind.
static bool ReadSettings(const cJSON *entry, PostFxParams *params)
{
    int field_count = 0;
    const PostFxField *fields = PostFX_Fields(&field_count);
    unsigned char *base = (unsigned char *)params;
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
            if (!ReadOptionalNumber(entry, field->key, field->minimum, field->maximum, (float *)(base + field->offset)))
            {
                return false;
            }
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
    PostFX_ClampParams(params); // Whole-number settings rounded, as the SETTINGS tab does
    return true;
}

// Parse one entry of "styles" into *out, looking its "palette" up in `palettes`. False (and the entry is skipped) on a
// bad name, label or setting, or an unknown palette.
static bool ParseStyle(const cJSON *entry, const NamedPalette *palettes, int palette_count, RenderStyle *out)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "name");
    const cJSON *label = cJSON_GetObjectItemCaseSensitive(entry, "label");
    if (!cJSON_IsObject(entry) || !cJSON_IsString(name) || !IsValidNewName(name->valuestring) ||
        (label && (!cJSON_IsString(label) || strlen(label->valuestring) >= STYLE_LABEL_MAX)))
    {
        return false;
    }

    RenderStyle style = {.params = POSTFX_PARAMS_NEUTRAL}; // Every setting the file leaves out is neutral
    strcpy(style.name, name->valuestring);
    if (label)
    {
        strcpy(style.label, label->valuestring);
    }
    else
    {
        // No label: the name in upper case.
        for (size_t i = 0; style.name[i] && i + 1 < STYLE_LABEL_MAX; i++)
        {
            style.label[i] = (char)toupper((unsigned char)style.name[i]);
        }
    }
    if (!ReadSettings(entry, &style.params))
    {
        return false;
    }

    // Optional palette, by name (how colours map onto it, palette_mode, is a setting read above).
    const cJSON *palette_name = cJSON_GetObjectItemCaseSensitive(entry, "palette");
    if (palette_name)
    {
        const NamedPalette *found = NULL;
        for (int i = 0; cJSON_IsString(palette_name) && i < palette_count; i++)
        {
            if (!strcmp(palettes[i].name, palette_name->valuestring))
            {
                found = &palettes[i];
            }
        }
        if (!found)
        {
            return false;
        }
        style.params.palette_count = found->count;
        memcpy(style.params.palette, found->rgb, sizeof found->rgb);
    }
    *out = style;
    return true;
}

// Append the styles of the file's "styles" array. Returns how many were added.
static int LoadStylesFromFile(void)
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
    const cJSON *styles = cJSON_GetObjectItemCaseSensitive(root, "styles");
    if (!cJSON_IsObject(root) || !cJSON_IsNumber(version) || version->valueint != STYLE_SCHEMA_VERSION ||
        !cJSON_IsArray(styles))
    {
        LOG_WARN("Invalid %s (needs schema_version %d and a styles array); using the built-in render styles\n",
                 STYLE_CATALOGUE_PATH, STYLE_SCHEMA_VERSION);
    }
    else
    {
        NamedPalette palettes[STYLE_CATALOGUE_MAX_PALETTES];
        int palette_count = ParsePalettes(cJSON_GetObjectItemCaseSensitive(root, "palettes"), palettes);
        int position = 0;
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, styles)
        {
            if (added >= STYLE_CATALOGUE_MAX_FILE_STYLES)
            {
                LOG_WARN("%s: more than %d styles; the rest are ignored\n", STYLE_CATALOGUE_PATH,
                         STYLE_CATALOGUE_MAX_FILE_STYLES);
                break;
            }
            if (ParseStyle(entry, palettes, palette_count, &s_styles[s_style_count]))
            {
                s_style_count++;
                added++;
            }
            else
            {
                LOG_WARN("%s: style %d is invalid (name, label, numbers, palette or palette_mode); skipped\n",
                         STYLE_CATALOGUE_PATH, position);
            }
            position++;
        }
    }
    cJSON_Delete(root); // Safe on NULL
    FS_FreeFileText(file_text);
    return added;
}

// Load the catalogue the first time any accessor needs it: OFF, then the file's styles (or the built-in fallback).
static void EnsureLoaded(void)
{
    if (s_loaded)
    {
        return;
    }
    s_loaded = true;
    s_styles[0] = s_style_off;
    s_style_count = 1;
    if (LoadStylesFromFile() == 0)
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

// ----------------------------------------------------------------------------------------
// Saving (SAVE AS STYLE)
// ----------------------------------------------------------------------------------------
// The file is parsed, the style entry replaced or added in the parsed tree, and the whole tree written back. cJSON's
// own printer puts every value on its own line (a 16-colour palette would take 18 lines), so the file is written with
// one palette or style per line instead, as it is written by hand.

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

// A styles.json entry for `params`: its name, its label (when not NULL), each setting of the settings table that is not
// neutral (a missing key reads as neutral, so the entry stays short) and its palette by name. NULL on failure.
static cJSON *BuildStyleEntry(const char *name, const char *label, const PostFxParams *params, cJSON *palettes)
{
    static const PostFxParams neutral = POSTFX_PARAMS_NEUTRAL;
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
    const PostFxField *fields = PostFX_Fields(&field_count);
    for (int i = 0; i < field_count; i++)
    {
        const PostFxField *field = &fields[i];
        const unsigned char *value = (const unsigned char *)params + field->offset;
        size_t size = (field->kind == POSTFX_FIELD_COLOUR)   ? 3 * sizeof(float)
                      : (field->kind == POSTFX_FIELD_CHOICE) ? sizeof(int)
                                                             : sizeof(float);
        if (!memcmp(value, (const unsigned char *)&neutral + field->offset, size))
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

    if (params->palette_count >= 2)
    {
        const char *palette = FindOrAddPalette(palettes, params, name);
        if (!palette)
        {
            cJSON_Delete(entry);
            return NULL;
        }
        cJSON_AddStringToObject(entry, "palette", palette);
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
// member of an object or array (a palette, a style) on its own indented line. Returns the length, or 0 on failure.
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

int StyleCatalogue_Save(const char *name, const PostFxParams *params)
{
    EnsureLoaded();
    if (!IsValidName(name) || !params)
    {
        LOG_WARN("Style not saved: a name is 1 to %d characters of a-z, 0-9, _ and -, and not off or inherit\n",
                 STYLE_NAME_MAX - 1);
        return -1;
    }

    // The file as it is (a missing or invalid file is not replaced: the catalogue would lose the styles it falls back on).
    char *file_text = FS_ReadFileText(STYLE_CATALOGUE_PATH);
    cJSON *root = file_text ? cJSON_Parse(file_text) : NULL;
    FS_FreeFileText(file_text);
    cJSON *styles = cJSON_GetObjectItemCaseSensitive(root, "styles");
    if (!cJSON_IsObject(root) || !cJSON_IsArray(styles))
    {
        LOG_WARN("Style not saved: %s is missing or invalid\n", STYLE_CATALOGUE_PATH);
        cJSON_Delete(root);
        return -1;
    }
    cJSON *palettes = cJSON_GetObjectItemCaseSensitive(root, "palettes");
    if (!cJSON_IsObject(palettes))
    {
        palettes = cJSON_AddObjectToObject(root, "palettes");
    }

    // The entry of that name, if the file has one (it is replaced in place, keeping its label).
    int existing = -1;
    const char *label = NULL;
    for (int i = 0; existing < 0 && i < cJSON_GetArraySize(styles); i++)
    {
        const cJSON *entry = cJSON_GetArrayItem(styles, i);
        const cJSON *entry_name = cJSON_GetObjectItemCaseSensitive(entry, "name");
        if (cJSON_IsString(entry_name) && !strcmp(entry_name->valuestring, name))
        {
            existing = i;
            const cJSON *entry_label = cJSON_GetObjectItemCaseSensitive(entry, "label");
            label = cJSON_IsString(entry_label) ? entry_label->valuestring : NULL;
        }
    }
    if (existing < 0 && s_style_count >= STYLE_CATALOGUE_MAX)
    {
        LOG_WARN("Style not saved: the catalogue is full (%d styles)\n", STYLE_CATALOGUE_MAX_FILE_STYLES);
        cJSON_Delete(root);
        return -1;
    }

    cJSON *entry = palettes ? BuildStyleEntry(name, label, params, palettes) : NULL;
    bool placed = entry && ((existing >= 0) ? cJSON_ReplaceItemInArray(styles, existing, entry)
                                            : cJSON_AddItemToArray(styles, entry));
    if (!placed)
    {
        cJSON_Delete(entry); // Safe on NULL; not owned by the tree when placing failed
    }
    bool written = placed && WriteCatalogueFile(root);
    cJSON_Delete(root);
    if (!written)
    {
        LOG_WARN("Style not saved: cannot write %s (or its palettes are full)\n", STYLE_CATALOGUE_PATH);
        return -1;
    }

    // Reload, so the catalogue holds the style exactly as the file now reads (indices of the other styles are kept).
    s_loaded = false;
    EnsureLoaded();
    int index = StyleCatalogue_FindByName(name);
    LOG_INFO("Style '%s' %s in %s\n", name, (existing >= 0) ? "replaced" : "saved", STYLE_CATALOGUE_PATH);
    return index;
}
