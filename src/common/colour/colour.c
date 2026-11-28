/**********************************************************************************************

 **********************************************************************************************/
#include "colour/colour.h"

#include <ctype.h>  // isspace, isxdigit, tolower
#include <stdio.h>  // snprintf
#include <string.h> // strlen, strcmp

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------

const GamePalette game_default_palette = {
	.dark = COLOUR_GAME_INK_RGBA,
	.light = COLOUR_GAME_PARCHMENT_RGBA,
	.muted = COLOUR_GAME_OLIVE_RGBA,
	.primary = COLOUR_GAME_TERRACOTTA_RGBA,
	.secondary = COLOUR_GAME_TEAL_RGBA,
	.axis_x = COLOUR_GAME_AXIS_X_RGBA,
	.axis_y = COLOUR_GAME_AXIS_Y_RGBA};

// Named game palette colours (the COLOUR_GAME_* set plus the two greys), the names prefabs, templates and colour
// fields accept.
typedef struct ColourName
{
	const char *name;
	ColourRgba colour;
} ColourName;

static const ColourName s_colour_names[] = {
	{"ink", COLOUR_GAME_INK_RGBA},
	{"parchment", COLOUR_GAME_PARCHMENT_RGBA},
	{"olive", COLOUR_GAME_OLIVE_RGBA},
	{"terracotta", COLOUR_GAME_TERRACOTTA_RGBA},
	{"teal", COLOUR_GAME_TEAL_RGBA},
	{"axis_x", COLOUR_GAME_AXIS_X_RGBA},
	{"axis_y", COLOUR_GAME_AXIS_Y_RGBA},
	{"light_grey", LIGHTGRAY_RGBA},
	{"grey", GRAY_RGBA}};

// Longest accepted colour text (a palette name or "#RRGGBBAA"), plus room for the terminator.
#define COLOUR_TEXT_MAX 32

//----------------------------------------------------------------------------------
// Functions Definition
//----------------------------------------------------------------------------------

bool Colour_FromName(const char *name, ColourRgba *out)
{
	if (!name || !out || strlen(name) >= COLOUR_TEXT_MAX)
	{
		return false;
	}
	char lower[COLOUR_TEXT_MAX];
	size_t i = 0;
	for (; name[i] != '\0'; i++)
	{
		lower[i] = (char)tolower((unsigned char)name[i]);
	}
	lower[i] = '\0';
	for (size_t n = 0; n < sizeof s_colour_names / sizeof s_colour_names[0]; n++)
	{
		if (strcmp(lower, s_colour_names[n].name) == 0)
		{
			*out = s_colour_names[n].colour;
			return true;
		}
	}
	return false;
}

// The value of one hex digit (the caller has checked it is one).
static unsigned char HexDigitValue(char digit)
{
	char c = (char)tolower((unsigned char)digit);
	return (unsigned char)((c >= 'a') ? (c - 'a' + 10) : (c - '0'));
}

bool Colour_ParseText(const char *text, ColourRgba *out)
{
	if (!text || !out)
	{
		return false;
	}

	// Trim spaces into a local copy.
	while (isspace((unsigned char)*text))
	{
		text++;
	}
	size_t length = strlen(text);
	while (length > 0 && isspace((unsigned char)text[length - 1]))
	{
		length--;
	}
	if (length == 0 || length >= COLOUR_TEXT_MAX)
	{
		return false;
	}
	char trimmed[COLOUR_TEXT_MAX];
	memcpy(trimmed, text, length);
	trimmed[length] = '\0';

	// A palette name first (names contain letters that are not hex digits, or an underscore).
	if (Colour_FromName(trimmed, out))
	{
		return true;
	}

	// Hex: 6 or 8 digits, with an optional leading '#'.
	const char *digits = (trimmed[0] == '#') ? trimmed + 1 : trimmed;
	size_t digit_count = strlen(digits);
	if (digit_count != 6 && digit_count != 8)
	{
		return false;
	}
	for (size_t i = 0; i < digit_count; i++)
	{
		if (!isxdigit((unsigned char)digits[i]))
		{
			return false;
		}
	}
	unsigned char channels[4] = {0, 0, 0, 255};
	for (size_t c = 0; c < digit_count / 2; c++)
	{
		channels[c] = (unsigned char)((HexDigitValue(digits[c * 2]) << 4) | HexDigitValue(digits[(c * 2) + 1]));
	}
	*out = (ColourRgba){channels[0], channels[1], channels[2], channels[3]};
	return true;
}

void Colour_FormatText(ColourRgba colour, char *out, size_t out_bytes)
{
	if (!out || out_bytes == 0)
	{
		return;
	}
	if (colour.a == 255)
	{
		snprintf(out, out_bytes, "#%02X%02X%02X", colour.r, colour.g, colour.b);
	}
	else
	{
		snprintf(out, out_bytes, "#%02X%02X%02X%02X", colour.r, colour.g, colour.b, colour.a);
	}
}
