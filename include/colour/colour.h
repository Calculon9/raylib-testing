/**********************************************************************************************
*
COLOUR MODULE
*
**********************************************************************************************/
#ifndef COLOUR_H
#define COLOUR_H

#include <stdbool.h>
#include <stddef.h>
#include "common/common.h"

// Semantic roles for colours used by game-world rendering and diagnostics.
typedef struct GamePalette
{
    ColourRgba dark;
    ColourRgba light;
    ColourRgba muted;
    ColourRgba primary;
    ColourRgba secondary;
    ColourRgba axis_x;
    ColourRgba axis_y;
} GamePalette;

extern const GamePalette game_default_palette;

// The named game palette colours ("ink", "parchment", "olive", "terracotta", "teal", "axis_x", "axis_y", "light_grey",
// "grey"), matched case-insensitively. Returns false (leaving *out untouched) for an unknown name.
bool Colour_FromName(const char *name, ColourRgba *out);

// Read a colour typed by the user or written in a file: "#RRGGBB" (opaque), "#RRGGBBAA", or a palette name (see
// Colour_FromName). The '#' is optional and leading / trailing spaces are ignored. Returns false (leaving *out
// untouched) for anything else.
bool Colour_ParseText(const char *text, ColourRgba *out);

// Write a colour as "#RRGGBB", or "#RRGGBBAA" when it is not fully opaque, into out (at least 10 bytes).
void Colour_FormatText(ColourRgba colour, char *out, size_t out_bytes);

#endif
