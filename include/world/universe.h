/**********************************************************************************************
*
UNIVERSE MODULE
*
A Universe is the top-level container for all worlds (2D and 3D), analogous to a root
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
#include "world/world2d.h"
#include "world/world3d.h"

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
// One nested world's storage: a 2D or a 3D container, whichever its `base.kind` says. Design: every container has the
// kind-neutral World as its first member, so the slot is read as a World through `base` (the union's common initial
// member) and as the typed container once the kind is known (World_As2d / World_As3d). The universe keeps ONE array
// of slots because the array order is the draw order and the ids resolve by scanning it.
typedef union WorldSlot
{
    World base;
    World2d world_2d;
    World3d world_3d;
} WorldSlot;

typedef struct Universe
{
    // World container
    WorldSlot worlds[UNIVERSE_MAX_WORLDS]; // Nested worlds in draw order; each slot holds a 2D or a 3D container
    int world_count;
    World2d root_world; // Spans the whole universe; holds objects not owned by any nested world. Always a 2D world.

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
    float next_gravity;        // A 2D world's in-plane (y) gravity
    float next_height_gravity; // A 2D world's height gravity as stored (positive = down); the NEW row shows z = -this
    int next_object_count;
    WorldKind next_kind; // The engine of the next world (WORLD_KIND_2D by default); see Universe_CreateWorld
    float next_origin_z; // A 3D world's root height of local z = 0 (World3d_SetOriginZ); unused by a 2D world
    float next_scale_z;  // A 3D world's z multiplier on |basis u| (World3d_SetScaleZ); unused by a 2D world
    Vector3d next_gravity3; // A 3D world's gravity as the real signed vector (x, y, z; z is -height_gravity); a 2D world uses next_gravity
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

// Scene restore support. Universe_Reset destroys every world (storage only; no EntityRegistry_Init, no wakes) and
// rebuilds an empty root while preserving the next_* creation defaults and spawn_step.
void Universe_Reset(Universe *u);
// Create a nested world of `kind` from a ready-made GridSpace2d: no camera marker, no starter objects, creation defaults
// untouched. Returns the world id (or INVALID_ENTITY_ID) and optionally the world pointer.
EntityId Universe_CreateWorldRaw(Universe *u, WorldKind kind, const GridSpace2d *space_g, float gravity,
                                 EntityId parent_id, World **out_world);
// Override a world's grid origin and frame local_min/local_max (the loader uses it for the root world).
void Universe_SetWorldExtents(World *world, Vector2d grid_origin, Vector2d local_min, Vector2d local_max);

// Why a hosted placement was refused (rules A1-A4 against every non-root ancestor, F5-F8 against the direct parent).
typedef enum FootprintFault
{
    FOOTPRINT_OK = 0,
    FOOTPRINT_NOT_AXIS_ALIGNED,    // A1: basis is not axis-aligned and upright
    FOOTPRINT_BAD_SCALE,           // A2: cell size is not a whole number or 1/n of the ancestor cell
    FOOTPRINT_NOT_INTEGRAL_ORIGIN, // A3: origin is not on a whole ancestor cell
    FOOTPRINT_EDGE_OFF_LATTICE,    // A4: a grid edge is not on a whole ancestor cell
    FOOTPRINT_OUTSIDE_PARENT,      // F5: footprint leaves the parent's grid
    FOOTPRINT_OVERLAPS_SIBLING,    // F6: footprint overlaps another hosted world
    FOOTPRINT_OVER_ABSENT,         // F7: footprint covers absent parent cells
    FOOTPRINT_ENTITY_INSIDE        // F8: a parent entity is inside the footprint
} FootprintFault;

// A proposed placement of a world below a (non-root) parent.
typedef struct HostedProposal
{
    EntityId world_id;        // World being edited; INVALID_ENTITY_ID for a world that is being created.
    EntityId parent_id;       // Proposed direct parent.
    Frame2d frame;            // Proposed frame (origin and basis in the parent's lattice units).
    int gx0, gy0, cols, rows; // Proposed grid: grid_origin and size (the footprint rectangle).
} HostedProposal;

// Validate a hosted placement without changing anything. The previous footprint (for F7) is derived from the stored
// world when its stored parent equals the proposed parent. F6 also skips `ignore_sibling_id` (a world about to be
// destroyed). `check_entities` enables F8 (off only for promotion). The proposal's frame is snapped to the parent's
// lattice first; a world hosted directly in the root is exempt and always valid. Descendants of world_id are
// validated too (their composed placement changes with this edit).
bool Universe_ValidateHostedPlacement(const Universe *u, const HostedProposal *proposal, bool check_entities,
                                      EntityId ignore_sibling_id, FootprintFault *out_fault);
// True when a world hosted in `world_id` covers lattice cell (lx, ly) of it (that cell is under a hosted footprint).
bool Universe_CellIsHosted(const Universe *u, EntityId world_id, int lx, int ly);

// Create a new ROOT-LEVEL world using the universe creation params at `origin_in_parent` (universe units); returns its
// id or INVALID_ENTITY_ID on failure. With next_kind WORLD_KIND_3D the world is a 3D world (World3d_Create),
// made before its starter objects, so it gets none (they are 2D entities). Worlds are nested afterwards by dragging (Universe_ReparentWorld).
EntityId Universe_CreateWorld(Universe *u, ColourRgba fill_colour, ColourRgba line_colour,
                            ColourRgba camera_marker_colour, Vector2d origin_in_parent);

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
    WORLD_GROWTH_REFUSED_FOOTPRINT, // A world hosted inside another world never grows.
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

// Find the DEEPEST nested world id at a universe-space point; INVALID_ENTITY_ID when none (never the root id).
EntityId Universe_FindWorldAt(const Universe *u, Vector2d universe_point);

// True when the root-space point lies inside the world's grid rectangle. The point is carried into the world's own
// local space with the true inverse of its composed local-to-root matrix, then tested half-open against the grid.
// Optionally returns the world-local point.
bool Universe_WorldContainsRootPoint(const World *world, Vector2d root_point, Vector2d *out_local);

// --- World hierarchy (the parent link is the world body's parent_id; the root is depth 0) ---
// Parent of a nested world (the root id for a root-level world); INVALID_ENTITY_ID for the root or an unknown id.
EntityId Universe_GetWorldParentId(const Universe *u, EntityId world_id);
// 0 for the root, 1..UNIVERSE_MAX_WORLD_DEPTH for nested worlds, -1 for an unknown id or a broken parent chain.
int Universe_GetDepth(const Universe *u, EntityId world_id);
// Copy the ids of the worlds hosted directly in `parent_id` (array = draw order) into out_ids; returns the count written.
int Universe_GetChildIds(const Universe *u, EntityId parent_id, EntityId *out_ids, int capacity);
// Copy every nested world id in draw order (pre-order depth-first) into out_ids; returns the count written.
int Universe_GetDrawOrder(const Universe *u, EntityId *out_ids, int capacity);
// Rebind the tunnel and bounds of a world and all its descendants, parents first. The root id rebinds everything.
void Universe_RebindSubtree(Universe *u, EntityId world_id);
// True when the world or any non-root ancestor is paused (the root's own mode is ignored).
bool Universe_IsWorldPaused(const Universe *u, const World *world);

// True when world and every ancestor it is nested in have WORLD_FLAG_VISIBLE, i.e. the world is drawn. Hiding a world
// hides everything nested inside it. The root world (no flags) is never asked: it is drawn through its entities only.
bool Universe_IsWorldVisible(const Universe *u, const World *world);

// The render style a world is drawn with: its own style id, else the nearest ancestor's, else WORLD_STYLE_INHERIT (0), which
// means the global style. See post_process.h.
int Universe_ResolveWorldStyle(const Universe *u, const World *world);
// Set a ROOT-LEVEL world's origin in universe space (live drag entry point); false for the root, a hosted world (moved
// only by Universe_ReparentWorld) or a non-finite origin.
bool Universe_SetWorldOrigin(Universe *u, EntityId world_id, Vector2d origin_in_parent);

// How far (in whole host cells, Chebyshev) a drop may be moved to find a valid position.
#define HOSTED_DROP_SEARCH_RADIUS 8
// Resolve a world drag release (or its ghost) to one drop. The host is the deepest world under `pointer_root` with
// `world_id`'s subtree excluded (the root id when none; always written to out_parent_id). The drop matrix is the world's
// local-to-root matrix, shifted by `drag_delta_root` only for a hosted world. Returns whether a valid placement exists;
// on success out_world_to_root is the LANDING local-to-root matrix, otherwise it stays the drop matrix. Changes nothing.
bool Universe_ResolveWorldDrop(const Universe *u, EntityId world_id, Vector2d pointer_root, Vector2d drag_delta_root,
                               EntityId *out_parent_id, Matrix3x3 *out_world_to_root);
// Move a nested world and its subtree under `new_parent_id` (the root id or a world id), landing at `world_to_root` or
// the closest valid position. False (nothing changed) when the move is refused; the same planner as the drop resolver.
bool Universe_ReparentWorld(Universe *u, EntityId world_id, EntityId new_parent_id, Matrix3x3 world_to_root);

// Find an entity by universal ID and optionally return its owning world id.
Newtonoid2d *Universe_GetEntityByID(const Universe *u, EntityId entity_id, EntityId *world_id_out);
// Whether entity_id names a live object: a 2D entity or a 3D body (both are entity ids with components), optionally
// returning the id of the world holding it. The kind-neutral lookup for code that works on ids (selection, panels,
// components); Universe_GetEntityByID and World3d_GetBody give the object's data.
bool Universe_FindEntity(const Universe *u, EntityId entity_id, EntityId *world_id_out);
// Check whether an entity pointer resolves to and is owned by the supplied world.
bool Universe_IsEntityOwnedByWorld(const Universe *u, const World *world,
                                   const Newtonoid2d *entity);
World *Universe_GetWorldById(Universe *u, EntityId world_id);
// The typed container of world `world_id`: the 2D container (the root world included) or the 3D container, or NULL
// when the id is unknown or names a world of the other kind.
World2d *Universe_GetWorld2dById(Universe *u, EntityId world_id);
World3d *Universe_GetWorld3dById(Universe *u, EntityId world_id);
// Id of the universe's root world (INVALID_ENTITY_ID only for a NULL universe or before Universe_Init).
EntityId Universe_GetRootWorldId(const Universe *u);
// True only when `id` is valid and names the root world; INVALID_ENTITY_ID is never root.
bool Universe_IsRootWorldId(const Universe *u, EntityId id);
// Id of nested world `index` (0..world_count-1), else INVALID_ENTITY_ID. For internal loops only.
EntityId Universe_GetWorldIdByIndex(const Universe *u, int index);
// Display ordinal only: nested array index of `world_id`, or -1 for the root, unknown or invalid ids. Never use as identity.
int Universe_GetWorldIndexById(const Universe *u, EntityId world_id);

// --- Camera control ---
// void Universe_ZoomCamera(Universe *u, float factor);
// void Universe_PanCamera(Universe *u, Vector2d delta);
// void Universe_RotateCamera(Universe *u, float angle_delta);

// --- Accessors ---
int Universe_GetWorldCount(const Universe *u);
// Resolves a nested world loop index (0..world_count-1), else NULL. Use only for loops inside one function;
// never store or pass the result across a deferral (compaction on delete invalidates it). Use ids otherwise.
World *Universe_GetWorld(Universe *u, int index);

#endif
