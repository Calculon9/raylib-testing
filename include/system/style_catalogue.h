/**********************************************************************************************
*
STYLE CATALOGUE MODULE
*
The world render styles and the effects presets, loaded once from resources/styles.json (see
.agents/tasks/style-catalogue-plan.md for the file format). Both are addressed by index: 0 is OFF
(built in: no post-processing, or every effect off), 1.. are the file's entries in list order, which
is the order the chips and the ` hotkey use. Files that persist a style or a preset (scenes,
settings.json) store its NAME, so reordering or adding entries never breaks a save.
*
The file holds a "palettes" map, an "effects" array (effects presets) and a "styles" array. A style
may name a palette ("palette") and an effects preset ("effects"); choosing the style then also
applies that preset. A missing or invalid file logs a warning and falls back to the built-in 16-BIT
and 8-BIT styles; a bad entry is skipped with a warning and the rest still load. The catalogue loads
on first use, so callers need no start-up order (it only reads a file; no graphics context is
needed). SAVE AS STYLE / SAVE AS EFFECTS (StyleCatalogue_Save / EffectsCatalogue_Save) write an
entry to the file and reload it.
*
**********************************************************************************************/
#ifndef STYLE_CATALOGUE_H
#define STYLE_CATALOGUE_H

#include "system/post_process.h" // PostFxParams, PostFxEffects

// Debug builds read and save the source tree's copy (RESOURCE_SOURCE_DIR, set by CMake), so a saved style is not
// overwritten by the build's resource copy; other builds use the copy beside the executable.
#ifdef RESOURCE_SOURCE_DIR
#define STYLE_CATALOGUE_PATH RESOURCE_SOURCE_DIR "styles.json"
#else
#define STYLE_CATALOGUE_PATH "resources/styles.json"
#endif
#define STYLE_CATALOGUE_MAX_FILE_STYLES 24                        // Styles read from the file (more are ignored)
#define STYLE_CATALOGUE_MAX (1 + STYLE_CATALOGUE_MAX_FILE_STYLES) // OFF + the file's styles
#define STYLE_INDEX_OFF 0                                         // The built-in OFF style (and OFF effects preset)
#define STYLE_NAME_MAX 24
#define STYLE_LABEL_MAX 16
#define STYLE_CATALOGUE_MAX_PALETTES 16 // Named palettes read from the file (more are ignored)
#define EFFECTS_CATALOGUE_MAX_FILE_PRESETS 16                            // Effects presets read from the file
#define EFFECTS_CATALOGUE_MAX (1 + EFFECTS_CATALOGUE_MAX_FILE_PRESETS) // OFF + the file's presets
#define STYLE_EFFECTS_NONE 0 // RenderStyle.effects of a style that names no effects preset

// One render style: its persisted name, its chip label and the post-process parameters it applies.
typedef struct RenderStyle
{
    char name[STYLE_NAME_MAX];   // Lower case, [a-z0-9_-]; never "inherit" (a world option, not a style)
    char label[STYLE_LABEL_MAX]; // Chip text
    PostFxParams params;         // Pixel size, colour levels, dither and palette (unused for OFF)
    int effects;                 // 1 + the effects preset it names, or STYLE_EFFECTS_NONE (keeps the chosen effects)
} RenderStyle;

// One effects preset: its persisted name, its chip label and the effects it applies.
typedef struct EffectsPreset
{
    char name[STYLE_NAME_MAX];   // Same rules as a style name
    char label[STYLE_LABEL_MAX]; // Chip text
    PostFxEffects effects;
} EffectsPreset;

// One named palette from the file's "palettes" map (the LOOK tab's palette row cycles through them).
typedef struct NamedPalette
{
    char name[STYLE_NAME_MAX + 8]; // The map key (a saved style's palette may be named style_name_2 ..)
    char label[STYLE_LABEL_MAX];   // The name in upper case (cut to fit), for the palette row
    int count;                     // 2 .. POSTFX_PALETTE_MAX colours
    float rgb[POSTFX_PALETTE_MAX][3];
} NamedPalette;

// Number of styles, OFF included (always at least 1).
int StyleCatalogue_Count(void);

// The style at `index`, or NULL when out of range.
const RenderStyle *StyleCatalogue_Get(int index);

// The index of the style called `name` ("off" is 0), or -1 when there is none.
int StyleCatalogue_FindByName(const char *name);

// Save `params` to the file as the style called `name` (rules as for the file's names), then reload the catalogue.
// A style of that name in the file is replaced in place (keeping its label and the effects preset it names); otherwise
// the style is added at the end, labelled with its name in upper case. Only the settings that differ from neutral are
// written; a palette is written by the name of a file palette with the same colours, or added under the style's name.
// The rest of the file is kept, one palette, preset or style per line. Returns the saved style's index, or -1 (with a
// warning in the log) when the name is invalid, the catalogue is full or the file cannot be read or written.
int StyleCatalogue_Save(const char *name, const PostFxParams *params);

// Number of named palettes read from the file (0 when it has none).
int StyleCatalogue_PaletteCount(void);

// The named palette at `index`, or NULL when out of range.
const NamedPalette *StyleCatalogue_GetPalette(int index);

// Number of effects presets, OFF included (always at least 1).
int EffectsCatalogue_Count(void);

// The effects preset at `index`, or NULL when out of range.
const EffectsPreset *EffectsCatalogue_Get(int index);

// The index of the effects preset called `name` ("off" is 0), or -1 when there is none.
int EffectsCatalogue_FindByName(const char *name);

// Save `effects` to the file as the preset called `name`, as StyleCatalogue_Save does for a style. Returns its index,
// or -1 (with a warning in the log).
int EffectsCatalogue_Save(const char *name, const PostFxEffects *effects);

#endif // STYLE_CATALOGUE_H
