/**********************************************************************************************
*
DEBUG OVERLAY SYSTEM MODULE
*
**********************************************************************************************/
#ifndef DEBUG_OVERLAY_SYSTEM_H
#define DEBUG_OVERLAY_SYSTEM_H

#include "math/cvectors2d.h"
#include "system/viewport_system.h"

typedef enum DebugOverlayId
{
    DEBUG_DASHBOARD = 0,
    DEBUG_VIEWPORT_GRID,
    DEBUG_WORLD_GRID,
    DEBUG_WORLD_GRID_LABELS,
    DEBUG_UNIVERSE_GRID_LABELS,
    DEBUG_UI_BORDERS,
    DEBUG_ENTITY_AXES,
    DEBUG_ENTITY_HULL,
    DEBUG_ENTITY_AABB,
    DEBUG_COLLISIONS, // Collision-marker entities (default OFF); gates their creation.
    DEBUG_ENTITY_CELLS, // The matter cells of the selected matter bodies (GIZMO_CELLS)
    DEBUG_ENTITY_NAMES, // Named bodies' names drawn above them (GIZMO_NAMES)
    DEBUG_COUNT
} DebugOverlayId;

extern bool ui_borders_enabled;

void ToggleDebug(DebugOverlayId overlay_id);
int IsDebugEnabled(DebugOverlayId overlay_id);
void UpdateDebugOverlayHotkeys(int screen_width,int screen_height, int screen_resolution_scalar,
                               float *viewport_target_game_logical_height, int *viewport_ui_scale_override);

// Draw overlays that depend on the universe/world transform chain.
void DrawUniverseDebugOverlays(void);

// Draw overlays that are global screen/viewport overlays.
void DrawGlobalDebugOverlays(void);

#endif