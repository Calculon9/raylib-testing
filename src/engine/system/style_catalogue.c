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
#include "filesystem/filesystem.h" // FS_ReadFileText / FS_FreeFileText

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
// not "inherit" (the world option), and not already in the catalogue.
static bool IsValidNewName(const char *name)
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
    PostFX_ClampParams(params); // Whole-number settings rounded, as the LOOK tab does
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
