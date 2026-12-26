/**********************************************************************************************
*
WORLD SYSTEM MODULE (display settings of the world views, and the command queue; see src/engine/system/world_system.c)
*
**********************************************************************************************/
#ifndef WORLD_SYSTEM_H
#define WORLD_SYSTEM_H
#include "common/common.h"
#include "math/cvectors2d.h"
#include "camera/camera.h"
#include "system/systems.h"
#include "system/viewport_system.h"
#include "world/universe.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// Panel Colour Pallette
#define COLOUR_WORLD_DARK_1 OLIVE_GARDEN_GREEN_D // BROWN_1_RGBA
// #define COLOUR_PANEL_MID_1 BEIGE_RGBA
#define COLOUR_WORLD__XIGHT_1 OLIVE_GARDEN_GREEN_XL // BROWN_1_RGBA_4
#define COLOUR_WORLD__LIGHT_1 OLIVE_GARDEN_GREEN_L // BROWN_1_RGBA_4

#define COLOUR_WORLD__LIGHT_3 OLIVE_GARDEN_CREAM

#define COLOUR_WORLD__DARK_2 OLIVE_GARDEN_TAN_D // DARKBROWN_RGBA
// #define COLOUR_PANEL_MID_2 BROWN_2_RGBA_1
#define COLOUR_WORLD_LIGHT_2 OLIVE_GARDEN_TAN_L // BROWN_2_RGBA_4

#define COLOUR_ERROR RED_ERROR_RGBA
#define COLOUR_WARNING YELLOW_WARNING_RGBA
//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------



// Game viewport placement in logical units inside the full screen layout.
// extern Vector2d game_viewport_local_origin, game_viewport_local_end;// = {0};
// extern Vector2d game_viewport_local_resolution;// = {0};

// Game viewport in pixel-space (destination area for world/universe rendering).
// extern Vector2d game_viewport_pixel_origin, game_viewport_pixel_end;// = {0};
// extern Vector2d game_viewport_pixel_u;// = {75, 0};
// extern Vector2d game_viewport_pixel_v;// = {0, 75};
//extern Camera2d camera_world;// = {0};

extern bool world_grid_debug_labels_enabled;

// How the world grid overlay is drawn. The world grid toolbar toggle cycles FULL -> BORDER -> OFF.
typedef enum WorldGridMode
{
    WORLD_GRID_MODE_FULL = 0, // Thin grid lines plus the bold world border (and debug labels, if on).
    WORLD_GRID_MODE_BORDER,   // Only the bold world border: the outline of the present cells.
    WORLD_GRID_MODE_OFF,      // No grid lines and no border (cell fills still draw).
    WORLD_GRID_MODE_COUNT
} WorldGridMode;

// World grid display mode (view/display setting). Default FULL (the previous "grid ON"). Owned
// here; the debug-overlay facade's DEBUG_WORLD_GRID case cycles it and reports it as enabled
// whenever anything (grid or border) is visible.
extern WorldGridMode world_grid_mode;

// typedef struct {
//     Texture *texture;
// } UIImageData;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
void ProcessCommandQueue(void);
#endif
