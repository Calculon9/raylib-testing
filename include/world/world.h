/**********************************************************************************************
*
WORLD MODULE
*
**********************************************************************************************/
#ifndef WORLD_H
#define WORLD_H
#include "common/common.h"
#include "physics/physics.h"
#include "math/coordinate_space.h"
#include "events/events.h"
#include "system/systems.h"
#include "world/cell_occupancy.h" // CellOccupancy (World2d.cell_occupancy)
#include "world/contact_cache.h" // ContactCache (pure; the per-frame solver is in world_contact_solver.c)
#include "world/contact_persist.h" // ContactPersist (pure, header-only): which pairs touched on recent frames
#include "world/sleep_wake.h" // Static sleepers and event waking (pure; the per-frame passes are in world_sleep_wake.c)
#include "system/texture_registry.h" // TextureId (for TilePalette_TextureForType)
#include "world/world_kind.h" // WorldKind (World2d.kind)

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef enum WorldFlags
{
    WORLD_FLAG_NONE = 0,
    // Bits 0, 2, 3, 4 and 5 are free: the unused ACTIVE, SELECTABLE, PHYSICS_ENABLED, SPAWNS_ENABLED and LOCKED flags
    // were removed (pause and run use World2d.mode). The remaining values are unchanged.
    WORLD_FLAG_VISIBLE = 1 << 1,   // Drawn (grid, cells and entities), along with every world nested inside it. See Universe_IsWorldVisible.
    WORLD_FLAG_DRAGGABLE = 1 << 6, // May be dragged in the editor (moved, or nested into another world).
} WorldFlags;

// World flag / world mode names for saves. WorldFlags_ToNames writes the name of each bit set into out_names (at
// most capacity) and returns the count (static strings). The FromName lookups take lower-case names and return false
// when unknown; WorldMode_ToName returns NULL for an out-of-range mode. Defined in world.c.
size_t WorldFlags_ToNames(WorldFlags flags, const char **out_names, size_t capacity);
bool WorldFlag_FromName(const char *lower_name, WorldFlags *out_bit);
const char *WorldMode_ToName(WorldMode mode);
bool WorldMode_FromName(const char *lower_name, WorldMode *out_mode);

typedef enum
{
    CMD_CLEAR_OBJECT_FLAG,
    CMD_SET_OBJECT_FLAG,
    CMD_DELETE_OBJECT,
} WorldCmdType;

typedef struct World2d
{
    GridSpace2d grid_space; // The coordinate space of the world, containing the basis vectors and line segments for drawing the world (if applicable)
    FrameTunnel tunnel; // Transform from world-local to universe coordinates
    LArray objects;
    LArray collisions;
    LArray hit_events;            // HitEvent queue: filled by contact detection, drained by DamageSystem_Update before the solve.
    ContactCache contact_cache;   // Cached contacts + warm-start table (detect emits, solve iterates); rebuilt every tick.
    ContactPersist contact_persist; // Pairs that touched on recent frames (new / gone contact detection for sleepers); persists across ticks.
    SleepWakeScratch sleep_wake_scratch; // Wake-pass id lists (reused every tick).
    CellOccupancy cell_occupancy; // Sparse per-cell entity lists (occupied cells only); rebuilt every tick and by RefreshWorldSpatialMap.
    FlatMapInt resolved_collisions;
    LArray scheduled_world_cmds;
    float gravity;        // In-plane gravity: pulls along +y on the ground plane (a side-view world; 0 for top-down)
    float height_gravity; // Pulls airborne bodies (z > 0) back down to the ground (default NEWTONOID_HEIGHT_GRAVITY)
    WorldFlags flags;
    WorldMode mode;
    int style_id; // Render style of this world: 0 inherits (the parent world's style, else the global one), else a PostFX world style id (see post_process.h).
    struct Universe *universe; // Owning universe used for world-level context and lifetime.
    Vector2d uni_coords_center; // Mirror of frame.origin_in_parent: the position of local (0,0) in the PARENT world's local lattice units (universe space for a root-level world). After world growth the grid itself may extend to negative local coordinates (see Space2d.grid_origin).
    Matrix2x2 bounds; // Cached ROOT-space AABB of the world's grid rectangle (composed through every ancestor); only meaningful when bounds_valid.
    bool bounds_valid;
    EntityId camera_marker_id; // Entity ID of this world's camera-position marker, if any.
    // The engine that simulates the world, fixed at creation: the 2D engine (its `objects`), or the 3D engine (its
    // bodies in `world3d`, see world/world3d.h; set by World3d_AttachToWorld). Everything above is shared by both.
    WorldKind kind;
    struct World3d *world3d; // WORLD_KIND_3D only (heap, so it survives the world array's compaction); else NULL
    // The debris of its 2D matter entities (world/matter_debris.h: particles, debris entities, this update's hits),
    // made on first use by MatterEntity_Debris (heap, as world3d) and freed with the world; NULL until then. A 3D
    // world's is in its world3d.
    struct MatterWorld3d *matter2d;
} World2d;

// Shared tile palette accessors, backed by the data-driven tile catalogue (tile_catalogue.c).
// TilePalette_TypeCount returns the number of palette entries (valid tile_type values are
// 0 .. count-1); TilePalette_ColourForType resolves a tile_type to its fill colour, falling back
// to default_colour for index 0 and any out-of-range index; TilePalette_TextureForType resolves a
// tile_type to its texture handle (INVALID_TEXTURE_ID for index 0, out-of-range, or a type with no
// texture). ColourRgba is in scope via common.h; TextureId via system/texture_registry.h.
int        TilePalette_TypeCount(void);
ColourRgba TilePalette_ColourForType(int tile_type, ColourRgba default_colour);
TextureId  TilePalette_TextureForType(int tile_type);
// Resolve a tile_type to the behaviour flags its type confers (SOLID/WALKABLE/HAZARDOUS). Index 0
// (grid-default) and any out-of-range index return CELL_FLAG_NONE. Never returns CELL_FLAG_PRESENT
// (occupancy is not a material property). CellFlags is in scope via math/coordinate_space.h.
CellFlags  TilePalette_BehaviourForType(int tile_type);
// Resolve a tile_type to its tile name (the file stem / id stored in the catalogue). Returns a
// borrowed const char* into the catalogue's own storage (never allocates). Index 0 (the
// grid-default sentinel) and any out-of-range index return a safe "<unknown>" literal, mirroring
// the colour/texture/behaviour accessors' fallback contract.
const char *TilePalette_NameForType(int tile_type);
// Reverse of TilePalette_NameForType: find the tile_type whose name matches (case-sensitive). An empty or NULL
// name is the grid default and yields type 0. Returns false (leaving *out_type at 0) for an unknown name.
bool TilePalette_TypeFromName(const char *name, int *out_type);

typedef struct
{
    WorldCmdType type;
    EntityId target_id;
    int payload_value;   // Reuse this slot for flags, statuses, etc.
    int interval_frames; // How often to run it (e.g., 60 for once per 60 frames)
    int run_count;       // Counts down or up to track the elapsed frames
    int run_limit;
    int frame_count;
    int initial_frame_delay;
    bool active; // Can toggle this schedule on or off
} WorldCommand;

typedef struct AxisIntersectionRange2d
{
    Vector2d start; // The 2D world coordinate where the overlap begins
    Vector2d end;   // The 2D world coordinate where the overlap ends
} AxisIntersectionRange2d;

typedef struct CollisionResult_SAT
{
    Polar2d u_unit_axis;          // normalized vector representing one of the potential separating axes (the "u" axis of entity A)
    Polar2d v_unit_axis;          // normalized vector representing one of the potential separating axes (the "v" axis of entity A)
    Polar2d separating_unit_axis; // either u_unit_axis or v_unit_axis, depending on which has the least penetration (smallest overlap distance)
    Matrix2x2 collision_box;      // The collision box of the two objects
    Vector2d collision_normal;     // Unit normal directed from entity A towards entity B
    Vector2d contact_point;        // World-space point where the impulse is applied
    float penetration_depth;      // How much the objects are overlapping along the separating_unit_axis (the smaller this value, the less deep the collision is, and the easier it will be to resolve)
    // AxisIntersectionRange2d overlap_range_a; // The range along the separating axis where the vertices of object A are located (the "shadow" of object A on the separating axis)
    // AxisIntersectionRange2d overlap_range_b; // The range along the separating axis where the vertices of object B are located (the "shadow" of object B on the separating axis)
    Newtonoid2d *entity_a;
    Newtonoid2d *entity_b;
    Newtonoid2d *penetrating_entity; // The entity that is actually penetrating the other
    bool is_colliding;
} CollisionResult_SAT;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------
extern World2d world_1;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
void UpdateWorld(World2d *world, float delta_time);
EntityId AddObjectToWorld(World2d *world, Newtonoid2d *object, EntityId parent_id);
// How many objects a world holds: its 2D entities plus, for a 3D world, its 3D bodies (the World Manager's count).
int World_ObjectCount(const World2d *world);
// Move an entity or a 3D body to destination_coords (world-local) in destination_world, keeping its id and
// components. Across kinds it changes form: a 2D entity moving into a 3D world becomes a 3D body standing there
// (EntityFactory_Body3dParamsOf), and a 3D body moving into a 2D world becomes an entity (EntityFactory_EntityOfBody3d).
// Returns the id, or INVALID_ENTITY_ID (it is left where it was) when refused.
EntityId MoveObjectBetweenWorlds(World2d *source_world, World2d *destination_world,
                                 EntityId object_id, EntityId destination_parent_id,
                                 Vector2d destination_coords);
// Vector2d GetCellIndicesFromCoordinates(Vector2d origin_coordinates, Vector2d input_coordinates, Basis2d basis);
// Field UpdateFieldCellValues(Field field);

#endif

/**********************************************************************************************
*
WORLD MODULE
*
**********************************************************************************************/
#ifndef WORLD_SYSTEM_H
#define WORLD_SYSTEM_H
#include "common/common.h"
#include "math/cvectors.h"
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

