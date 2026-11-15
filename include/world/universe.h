/**********************************************************************************************
*
UNIVERSE MODULE
*
A Universe is the top-level container for all World2d instances, analogous to a root
UIElement in the UI system. It owns the world array, the universe-space camera offset,
and all creation parameters for new worlds.
*
**********************************************************************************************/
#ifndef UNIVERSE_H
#define UNIVERSE_H

#include "common/common.h"
#include "input/pointer_input.h"
#include "input/drag_interaction.h"
#include "math/cvectors.h"
#include "camera/camera.h"
#include "world/world.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define UNIVERSE_MAX_WORLDS 16
// Deepest allowed world nesting: the root is depth 0, a world hosted directly in the root is depth 1.
#define UNIVERSE_MAX_WORLD_DEPTH 4

//----------------------------------------------------------------------------------
// View / display settings
//----------------------------------------------------------------------------------
// Universe-space grid-label visibility (view/display setting, not debug). Default OFF. Owned by
// the world layer; the debug-overlay facade's DEBUG_UNIVERSE_GRID_LABELS case delegates here.
extern bool universe_grid_labels_enabled;

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef struct Universe
{
    // World container
    World2d worlds[UNIVERSE_MAX_WORLDS];
    int world_count;
    World2d root_world; // Spans the whole universe; holds objects not owned by any nested world.

    // Universe-space camera (operates in world-local units)
    CameraController camera_ctrl;
    Camera2d camera;
    Vector2d resolution; // Total universe dimensions in universe logical units

    // Creation parameters for the next world
    Vector2d next_spawn; // World center in universe space; top-left is derived from this and world size
    Vector2d spawn_step;
    Vector2d next_resolution;
    Vector2d next_basis_u;
    Vector2d next_basis_v;
    float next_gravity;
    int next_object_count;
} Universe;

//----------------------------------------------------------------------------------
// Global Instance
//----------------------------------------------------------------------------------
extern Universe G_Universe;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

// Initialise the universe container with default values derived from the viewport.
void Universe_Init(Universe *u, Vector2d default_spawn, Vector2d default_new_world_resolution,
                   float default_gravity);

// Create a new world using the universe creation params; returns its id or INVALID_ENTITY_ID on failure.
EntityId Universe_CreateWorld(Universe *u, ColourRgba fill_colour, ColourRgba line_colour,
                            ColourRgba camera_marker_colour, Vector2d world_center_in_universe);

// Delete a nested world by id (the root is never deleted) and return whether the deletion succeeded.
bool Universe_DeleteWorld(Universe *u, EntityId world_id);

// Outcome of an attempt to grow a world's grid (see Universe_GrowWorldToInclude).
typedef enum WorldGrowthStatus
{
    WORLD_GROWTH_OK,
    WORLD_GROWTH_NOT_NEEDED,
    WORLD_GROWTH_REFUSED_NOT_ADJACENT,
    WORLD_GROWTH_REFUSED_CAP,
    WORLD_GROWTH_REFUSED_OVERLAP,
    WORLD_GROWTH_FAILED_ALLOC,
    WORLD_GROWTH_INVALID_WORLD
} WorldGrowthStatus;

// Grow nested world `world_id` so absolute lattice cell (lattice_x, lattice_y) is inside its grid.
// Validates root/invalid world, edge adjacency to a PRESENT cell, the 512 cap and overlap with other
// worlds (in that order), logs every refusal, and changes nothing on refusal or failure.
// NEVER CALL OUTSIDE THE COMMAND DRAIN (ProcessCommandQueue): growth reallocates the cell buffer.
WorldGrowthStatus Universe_GrowWorldToInclude(Universe *u, EntityId world_id, int lattice_x, int lattice_y);

// Shrink nested world `world_id` to the tight bounding box of its PRESENT cells after the cell at lattice
// (deleted_lx, deleted_ly) was cleared (no-op unless that cell was on an outer row/column). The box also keeps the
// cell holding each world-owned entity's centre, so no entity is stranded. Returns true when the grid was resized;
// a failed allocation leaves the world untouched. The root world is never trimmed.
// NEVER CALL OUTSIDE THE COMMAND DRAIN (ProcessCommandQueue): a trim reallocates the cell buffer.
bool Universe_TrimWorldToPresentCells(Universe *u, EntityId world_id, int deleted_lx, int deleted_ly);

// True when the lattice rectangle [x0,x1)x[y0,y1) of world `world_id`, mapped through its frame, strictly
// overlaps (deeper than eps universe units) the full grid parallelogram of any OTHER nested world.
bool Universe_StripOverlapsOtherWorld(const Universe *u, EntityId world_id, int x0, int y0, int x1, int y1, float eps);
// Update a world's basis and dependent transforms; returns false for invalid bases.
bool Universe_SetWorldBasis(Universe *u, EntityId world_id, Vector2d basis_u, Vector2d basis_v);

// Draw all worlds at their universe positions (depth-first: a parent, then each of its hosted worlds).
void Universe_Draw(Universe *u);

// Find the DEEPEST nested world id at a universe-space point; INVALID_ENTITY_ID when none (never the root id).
EntityId Universe_FindWorldAt(const Universe *u, Vector2d universe_point);

// True when the root-space point lies inside the world's grid rectangle. The point is carried into the world's own
// local space with the true inverse of its composed local-to-root matrix, then tested half-open against the grid.
// Optionally returns the world-local point.
bool Universe_WorldContainsRootPoint(const World2d *world, Vector2d root_point, Vector2d *out_local);

// --- World hierarchy (the parent link is the world body's parent_id; the root is depth 0) ---
// Parent of a nested world (the root id for a root-level world); INVALID_ENTITY_ID for the root or an unknown id.
EntityId Universe_GetWorldParentId(const Universe *u, EntityId world_id);
// 0 for the root, 1..UNIVERSE_MAX_WORLD_DEPTH for nested worlds, -1 for an unknown id or a broken parent chain.
int Universe_GetDepth(const Universe *u, EntityId world_id);
// Copy the ids of the worlds hosted directly in `parent_id` (array = draw order) into out_ids; returns the count written.
int Universe_GetChildIds(const Universe *u, EntityId parent_id, EntityId *out_ids, int capacity);
// True when any world is hosted directly in `world_id`.
bool Universe_HasChildren(const Universe *u, EntityId world_id);
// Copy every nested world id in draw order (pre-order depth-first) into out_ids; returns the count written.
int Universe_GetDrawOrder(const Universe *u, EntityId *out_ids, int capacity);
// Rebind the tunnel and bounds of a world and all its descendants, parents first. The root id rebinds everything.
void Universe_RebindSubtree(Universe *u, EntityId world_id);
// Convert a root-space point into the local space of the PARENT of `world_id` (unchanged for a root-level world).
Vector2d Universe_ParentLocalFromRoot(const Universe *u, EntityId world_id, Vector2d root_point);
// True when the world or any non-root ancestor is paused (the root's own mode is ignored).
bool Universe_IsWorldPaused(const Universe *u, const World2d *world);
// Set a nested world's origin in its parent's local lattice units (drag/edit entry point); false when refused.
bool Universe_SetWorldOrigin(Universe *u, EntityId world_id, Vector2d origin_in_parent);

// Find an entity by universal ID and optionally return its owning world id.
Newtonoid2d *Universe_GetEntityByID(const Universe *u, EntityId entity_id, EntityId *world_id_out);
// Check whether an entity pointer resolves to and is owned by the supplied world.
bool Universe_IsEntityOwnedByWorld(const Universe *u, const World2d *world,
                                   const Newtonoid2d *entity);
World2d *Universe_GetWorldById(Universe *u, EntityId world_id);
// Id of the universe's root world (INVALID_ENTITY_ID only for a NULL universe or before Universe_Init).
EntityId Universe_GetRootWorldId(const Universe *u);
// True only when `id` is valid and names the root world; INVALID_ENTITY_ID is never root.
bool Universe_IsRootWorldId(const Universe *u, EntityId id);
// Id of nested world `index` (0..world_count-1), else INVALID_ENTITY_ID. For internal loops only.
EntityId Universe_GetWorldIdByIndex(const Universe *u, int index);
// Display ordinal only: nested array index of `world_id`, or -1 for the root, unknown or invalid ids. Never use as identity.
int Universe_GetWorldIndexById(const Universe *u, EntityId world_id);

// --- Camera control ---
Camera2d *Universe_GetCamera(Universe *u);
// void Universe_ZoomCamera(Universe *u, float factor);
// void Universe_PanCamera(Universe *u, Vector2d delta);
// void Universe_RotateCamera(Universe *u, float angle_delta);

// --- Accessors ---
int Universe_GetWorldCount(const Universe *u);
// Resolves a nested world loop index (0..world_count-1), else NULL. Use only for loops inside one function;
// never store or pass the result across a deferral (compaction on delete invalidates it). Use ids otherwise.
World2d *Universe_GetWorld(Universe *u, int index);

#endif
