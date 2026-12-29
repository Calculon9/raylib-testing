/**********************************************************************************************
*
COMMON MODULE
*
**********************************************************************************************/

#ifndef COMMON_H
#define COMMON_H

// 1. External dependencies
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#include "common/log.h"
#include "memory/cmemory.h"
#include "math/cvectors2d.h"
#include "math/helpers.h"
#include "math/cmath.h"
#include "collections/dynamic_array.h"
#include "collections/linear_array.h"
#include "collections/slot_map.h"
#include "collections/flat_map.h"
#include <assert.h>
#include "entities/entity_id.h"

// Check if DEBUG is defined (usually passed by your compiler/IDE)
// Logging: colour codes, rate limiting and one-line formatting live in common/log.h and src/common/log.c.
// Each message prints exactly one line whether or not its format string ends in '\n'. Every macro has its own
// per-call-site token bucket using the global per-level defaults (Log_SetLevelLimits); levels can be switched on or off at runtime (Log_SetLevelEnabled, RAYLIB_LOG); the *_LIMIT variants
// override them at one site: burst = messages allowed at once, rate_per_sec = refill rate (0 = burst only).

// LOG_ERROR, LOG_WARN (always on, Debug and Release) and LOG_PROFILE are defined in common/log.h so low-level
// headers such as collections/collection_internal.h can use them without including this file.

// --- DEBUG ONLY (Info/Logs disappear entirely in Release mode) ---
//#define DEBUG
#ifdef DEBUG
    #define LOG_INFO(fmt, ...) LOG_EMIT_(LOG_LEVEL_INFO, LOG_USE_DEFAULT, 0.0f, fmt, ##__VA_ARGS__)
    #define LOG_INFO_LIMIT(burst, rate_per_sec, fmt, ...) LOG_EMIT_(LOG_LEVEL_INFO, burst, rate_per_sec, fmt, ##__VA_ARGS__)
#else
    // Compiled out, but the arguments are still checked against the format and count as used (if (0) is removed by the
    // compiler), so a variable kept only for a log line does not warn as unused in Release.
    #define LOG_INFO(fmt, ...) do { if (0) { LOG_EMIT_(LOG_LEVEL_INFO, LOG_USE_DEFAULT, 0.0f, fmt, ##__VA_ARGS__); } } while (0)
    #define LOG_INFO_LIMIT(burst, rate_per_sec, fmt, ...) do { if (0) { LOG_EMIT_(LOG_LEVEL_INFO, burst, rate_per_sec, fmt, ##__VA_ARGS__); } } while (0)
#endif
// Global Math Constants
#ifndef PI
    #define PI 3.14159265358979323846f
#endif
#define EPSILON 0.00001f


//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
//#define NEW_CIRCLOID() AllocateBytes(sizeof(Circloid))
//#define NEW_CIRCLOID() allocate_block(sizeof(Circloid))

// Element count of a fixed-size array (unsafe on decayed pointers).
#define ARRAY_COUNT(arr) (sizeof(arr) / sizeof((arr)[0]))

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef struct String32
{
    char string[32];
} String32;

typedef struct String64
{
    char string[64];
} String64;

typedef struct String128
{
    char string[128];
} String128;

typedef struct String256
{
    char string[256];
} String256;

//----------------------------------------------------------------------------------
// Color Type and Constants
//----------------------------------------------------------------------------------
typedef union
{
    struct
    {
        unsigned char r, g, b, a;
    };
    unsigned int rgba; // Access the whole thing at once
} ColourRgba;

// Some Basic Colors
#define COLOUR_UI_SAGE_RGBA (ColourRgba){ 111, 137, 119, 255 }
#define COLOUR_UI_PAPER_RGBA (ColourRgba){ 245, 241, 230, 255 }
#define COLOUR_UI_GOLD_RGBA (ColourRgba){ 230, 194, 119, 255 }
#define COLOUR_UI_TERRACOTTA_RGBA (ColourRgba){ 194, 105, 83, 255 }
#define COLOUR_UI_EARTH_TEAL_RGBA (ColourRgba){ 38, 101, 115, 255 }
#define COLOUR_UI_EARTH_OLIVE_RGBA (ColourRgba){ 121, 120, 49, 255 }
#define COLOUR_UI_EARTH_CREAM_RGBA (ColourRgba){ 242, 211, 172, 255 }
#define COLOUR_UI_EARTH_BROWN_RGBA (ColourRgba){ 166, 109, 60, 255 }
#define COLOUR_UI_EARTH_RUST_RGBA (ColourRgba){ 191, 78, 36, 255 }
#define COLOUR_UI_HARBOR_NAVY_RGBA (ColourRgba){ 28, 58, 67, 255 }
#define COLOUR_UI_HARBOR_SEAFOAM_RGBA (ColourRgba){ 86, 139, 127, 255 }
#define COLOUR_UI_HARBOR_SAND_RGBA (ColourRgba){ 239, 221, 184, 255 }
#define COLOUR_UI_HARBOR_CORAL_RGBA (ColourRgba){ 218, 117, 96, 255 }
#define COLOUR_GAME_INK_RGBA        (ColourRgba){ 24, 30, 35, 255 }
#define COLOUR_GAME_PARCHMENT_RGBA  (ColourRgba){ 232, 224, 198, 255 }
#define COLOUR_GAME_OLIVE_RGBA      (ColourRgba){ 96, 108, 56, 150 }
#define COLOUR_GAME_TERRACOTTA_RGBA (ColourRgba){ 194, 105, 83, 255 }
#define COLOUR_GAME_TEAL_RGBA       (ColourRgba){ 86, 139, 127, 230 }
#define COLOUR_GAME_AXIS_X_RGBA     (ColourRgba){ 218, 117, 96, 220 }
#define COLOUR_GAME_AXIS_Y_RGBA     (ColourRgba){ 86, 139, 127, 220 }
#define COLOUR_GAME_AXIS_Z_RGBA     (ColourRgba){ 96, 128, 218, 220 }
#define LIGHTGRAY_RGBA  (ColourRgba){ 200, 200, 200, 255 }   // Light Gray
#define GRAY_RGBA       (ColourRgba){ 130, 130, 130, 255 }   // Gray
#define DARKGRAY_RGBA   (ColourRgba){ 80, 80, 80, 255 }      // Dark Gray
#define YELLOW_RGBA     (ColourRgba){ 253, 249, 0, 255 }     // Yellow
#define GOLD_RGBA       (ColourRgba){ 255, 203, 0, 255 }     // Gold
#define ORANGE_RGBA     (ColourRgba){ 255, 161, 0, 255 }     // Orange
#define PINK_RGBA       (ColourRgba){ 255, 109, 194, 255 }   // Pink
#define RED_RGBA        (ColourRgba){ 230, 41, 55, 255 }     // Red
#define MAROON_RGBA     (ColourRgba){ 190, 33, 55, 255 }     // Maroon
#define GREEN_RGBA      (ColourRgba){ 0, 228, 48, 255 }      // Green
#define LIME_RGBA       (ColourRgba){ 0, 158, 47, 255 }      // Lime
#define DARKGREEN_RGBA  (ColourRgba){ 0, 117, 44, 255 }      // Dark Green
#define SKYBLUE_RGBA    (ColourRgba){ 102, 191, 255, 255 }   // Sky Blue
#define BLUE_RGBA       (ColourRgba){ 0, 121, 241, 255 }     // Blue
#define DARKBLUE_RGBA   (ColourRgba){ 0, 82, 172, 255 }      // Dark Blue
#define PURPLE_RGBA     (ColourRgba){ 200, 122, 255, 255 }   // Purple
#define VIOLET_RGBA     (ColourRgba){ 135, 60, 190, 255 }    // Violet
#define DARKPURPLE_RGBA (ColourRgba){ 112, 31, 126, 255 }    // Dark Purple
#define BEIGE_RGBA      (ColourRgba){ 211, 176, 131, 255 }   // Beige
#define BROWN_1_RGBA      (ColourRgba){ 127, 106, 79, 255 }    // Brown
#define BROWN_1_RGBA_2    (ColourRgba){ 127, 106, 79, 127 }    // Brown
#define BROWN_1_RGBA_3    (ColourRgba){ 127, 106, 79, 85 }    // Brown
#define BROWN_1_RGBA_4    (ColourRgba){ 127, 106, 79, 64 }    // Brown
#define BROWN_2_RGBA_1    (ColourRgba){150, 115, 70, 255}    // Brown
#define DARKBROWN_RGBA  (ColourRgba){ 76, 63, 47, 255 }      // Dark Brown
#define WHITE_RGBA      (ColourRgba){ 255, 255, 255, 255 }   // White
#define BLACK_RGBA      (ColourRgba){ 0, 0, 0, 255 }         // Black
#define BLANK_RGBA      (ColourRgba){ 0, 0, 0, 0 }           // Blank (Transparent)
#define MAGENTA_RGBA    (ColourRgba){ 255, 0, 255, 255 }     // Magenta
#define RED_ERROR_RGBA (ColourRgba){ 0, 0, 0, 255 }  
#define YELLOW_WARNING_RGBA (ColourRgba){ 255, 255, 176, 255 }

// OLIVE GARDEN
#define OLIVE_GARDEN_GREEN_XL (ColourRgba){ 96, 108, 56, 100 }
#define OLIVE_GARDEN_GREEN_L (ColourRgba){ 96, 108, 56, 255 }
#define OLIVE_GARDEN_GREEN_D (ColourRgba){ 40, 54, 24, 255 }
#define OLIVE_GARDEN_CREAM (ColourRgba){ 254, 250, 224, 255 }
#define OLIVE_GARDEN_TAN_L (ColourRgba){ 254, 250, 224, 255 }
#define OLIVE_GARDEN_TAN_D (ColourRgba){ 188, 108, 37, 255 }

// UI Teracotta
#define COLOURLESS_RGBA (ColourRgba){ 0, 0, 0, 0 }  
#define COLOUR_UI_SAGE_RGBA (ColourRgba){ 111, 137, 119, 255 }
#define COLOUR_UI_PAPER_RGBA (ColourRgba){ 245, 241, 230, 255 }
#define COLOUR_UI_GOLD_RGBA (ColourRgba){ 230, 194, 119, 255 }
#define COLOUR_UI_TERRACOTTA_RGBA (ColourRgba){ 194, 105, 83, 255 }

// UI Earth
#define COLOUR_UI_EARTH_TEAL_RGBA (ColourRgba){ 38, 101, 115, 255 }
#define COLOUR_UI_EARTH_OLIVE_RGBA (ColourRgba){ 121, 120, 49, 255 }
#define COLOUR_UI_EARTH_CREAM_RGBA (ColourRgba){ 242, 211, 172, 255 }
#define COLOUR_UI_EARTH_BROWN_RGBA (ColourRgba){ 166, 109, 60, 255 }
#define COLOUR_UI_EARTH_RUST_RGBA (ColourRgba){ 191, 78, 36, 255 }
//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
#endif
