/**********************************************************************************************
*
VIEWPORT SYSTEM MODULE
*
**********************************************************************************************/
#ifndef VIEWPORT_SYSTEM_H
#define VIEWPORT_SYSTEM_H

#include "math/cvectors.h"
#include "camera/camera.h"

typedef enum ViewportSpaceId
{
	VIEWPORT_SPACE_STATE_MANAGER = 0,
	VIEWPORT_SPACE_GAME,
	VIEWPORT_SPACE_RPANEL,
	VIEWPORT_SPACE_ENTITY_PANEL,
	VIEWPORT_SPACE_COUNT
} ViewportSpaceId;

typedef struct ViewportRegion
{
	// Logical/local space (game units)
	Vector2d local_origin;
	Vector2d local_end;
	Vector2d local_resolution;
	
	// Physical/pixel space
	Vector2d origin;
	Vector2d end;
	Vector2d resolution;
	Vector2d pixel_origin;
	Vector2d pixel_end;
	Vector2d pixel_u;
	Vector2d pixel_v;
	
	// Frame and tunnel for rendering
	Frame2d frame;
	FrameTunnel tunnel;
} ViewportRegion;

// Viewport regions for left panel, game region, and right panel.
extern ViewportRegion game_viewport;
extern ViewportRegion state_manager_viewport;
extern ViewportRegion rpanel_viewport;
extern ViewportRegion bottom_panel_viewport; // The bottom band between the left column and the utility panel (bottom panel)
extern ViewportRegion utility_panel_viewport;
// Left-column host below the State Manager (same width, same height factor as the utility host on the
// right): the CAMERA / GRAPHICS tabs of the visual panel.
extern ViewportRegion visual_panel_viewport;
// Thin horizontal band across the top of the central column (between the left and right
// panels) that hosts the read-only info strip. Carved out of the game viewport's top so the
// strip never overlaps the world render region.
extern ViewportRegion info_strip_viewport;
// Thin horizontal band across the BOTTOM of the central content column (between the left and right
// panels, below the game viewport and above the bottom entity band) that hosts the read-only
// contextual detail strip. Same height as the info strip. Carved out of the game viewport's bottom
// so the strip never overlaps the world render region.
extern ViewportRegion detail_strip_viewport;
// Thin vertical band reserved on the FAR LEFT of the screen (outside/left of the left panel) that
// hosts the vertical tool toolbar. Carved out of the left edge so it never overlaps the left
// panel, the world render region, or the right panel.
extern ViewportRegion toolbar_viewport;

// Resolve logical and pixel-space regions for left panel, game region, and right panel.
// game_pixels_per_unit_override <= 0 uses dynamic scaling from target game logical height.
void InitViewportLayout(int screen_width, int screen_height, int game_pixels_per_unit_override);

// Configure desired game logical height used when game_pixels_per_unit_override <= 0.
void SetViewportTargetLogicalHeight(float logical_height);

// Configure the UI pixel scale override (screen pixels per UI pixel); <= 0 means automatic
// (derived from the screen height). Takes effect on the next InitViewportLayout.
void SetViewportUIScaleScalar(int ui_scale);
// Largest UI pixel scale an override may request.
#define VIEWPORT_UI_MAX_PIXEL_SCALE 6
// Integer number of screen pixels one UI pixel (one UI layout unit) is drawn at. Always >= 1.
int GetViewportUIPixelScale(void);

// Configure left/right panel width ratios before layout initialisation.
void SetViewportPanelRatios(float left_panel_ratio, float right_panel_ratio);

// Test a screen-space point against a viewport's transformed local bounds.
bool ViewportRegion_ContainsPixel(const ViewportRegion *region, Vector2d pixel_coords);

// Runtime debug utilities to inspect and modify viewport-space basis vectors.
bool SetViewportSpaceBasis(ViewportSpaceId space_id, Vector2d basis_u, Vector2d basis_v);
void ResetViewportSpaceBasis(ViewportSpaceId space_id);

// Viewport debug overlay helpers.
void DrawViewportDebugGrid(void);
void ToggleViewportDebugGrid(void);
int IsViewportDebugGridEnabled(void);

// Viewport center helpers.
Vector2d ResolveGameViewportPixelCenter(void);
Vector2d ResolveGameViewportLocalCenter(void);

#endif
