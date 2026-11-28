/**********************************************************************************************
*
STYLE CATALOGUE MODULE
*
The world render styles, loaded once from resources/styles.json (see
.agents/tasks/style-catalogue-plan.md for the file format). A style is addressed by its index:
0 is OFF (built in, no post-processing), 1.. are the file's styles in list order, which is the
order the STYLE chips, the World Manager chips and the ` hotkey use. Files that persist a style
(scenes, settings.json) store its NAME, so reordering or adding styles never breaks a save.
*
A missing or invalid file logs a warning and falls back to the built-in 16-BIT and 8-BIT styles;
a bad entry is skipped with a warning and the rest still load. The catalogue loads on first use,
so callers need no start-up order (it only reads a file; no graphics context is needed).
*
**********************************************************************************************/
#ifndef STYLE_CATALOGUE_H
#define STYLE_CATALOGUE_H

#include "system/post_process.h" // PostFxParams

#define STYLE_CATALOGUE_PATH "resources/styles.json"
#define STYLE_CATALOGUE_MAX_FILE_STYLES 16                        // Styles read from the file (more are ignored)
#define STYLE_CATALOGUE_MAX (1 + STYLE_CATALOGUE_MAX_FILE_STYLES) // OFF + the file's styles
#define STYLE_INDEX_OFF 0                                         // The built-in OFF style
#define STYLE_NAME_MAX 24
#define STYLE_LABEL_MAX 16
#define STYLE_CATALOGUE_MAX_PALETTES 16 // Named palettes read from the file (more are ignored)

// One render style: its persisted name, its chip label and the post-process parameters it applies.
typedef struct RenderStyle
{
    char name[STYLE_NAME_MAX];   // Lower case, [a-z0-9_-]; never "inherit" (a world option, not a style)
    char label[STYLE_LABEL_MAX]; // Chip text
    PostFxParams params;         // Pixel size, colour levels, dither and palette (unused for OFF)
} RenderStyle;

// Number of styles, OFF included (always at least 1).
int StyleCatalogue_Count(void);

// The style at `index`, or NULL when out of range.
const RenderStyle *StyleCatalogue_Get(int index);

// The index of the style called `name` ("off" is 0), or -1 when there is none.
int StyleCatalogue_FindByName(const char *name);

#endif // STYLE_CATALOGUE_H
