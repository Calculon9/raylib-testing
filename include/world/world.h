/**********************************************************************************************
*
WORLD MODULE (the kind-neutral part)
*
A world is a node of the universe tree: an id, a place (grid, frame, placement), a parent, flags, a mode and a render
style. That is `World`, below. Each kind of world adds its own simulation state around it and has its own container:
    World2d (world/world2d.h)  the 2D / 2.5D engine: its entities, contacts and spatial map
    World3d (world/world3d.h)  the 3D engine: its rigid bodies and solver
Both embed a `World` as their FIRST member, so a pointer to either converts to a `World *` (&container->base) and back
(World_As2d / World_As3d, which check the kind). Everything kind-neutral works on `World *`: the universe (nesting,
hosting, draw order, visibility, pause, growth and trim), saving a world's own properties, the World Manager, lighting
and picking. Code that needs the entities or the bodies asks for the typed container.
*
**********************************************************************************************/
#ifndef WORLD_H
#define WORLD_H
#include "common/common.h"
#include "physics/physics.h"
#include "math/coordinate_space.h"
#include "system/systems.h"
#include "resources/texture_registry.h" // TextureId (for TilePalette_TextureForType)
#include "world/world_kind.h" // WorldKind (World.kind)
#include "world/world_entry.h" // WorldEntry (World.entry)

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
    // were removed (pause and run use World.mode). The remaining values are unchanged.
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

// The kind-neutral part of a world: the first member of World2d and of World3d (see the module comment). Design: the
// base is at offset 0 of each container, so converting a container pointer costs nothing, and the universe keeps one
// array of worlds (draw order) as a union of the containers (Universe.worlds, WorldSlot).
typedef struct World
{
    WorldKind kind;         // The engine that simulates the world, fixed at creation (WORLD_KIND_2D / WORLD_KIND_3D)
    GridSpace2d grid_space; // The coordinate space of the world: basis vectors, cells and line segments, plus the world's own body (id, parent id, frame)
    FrameTunnel tunnel;     // Transform from world-local to universe coordinates
    float gravity;          // In-plane gravity: pulls along +y on the ground plane (a side-view world; 0 for top-down)
    float height_gravity;   // Pulls airborne bodies (z > 0) back down to the ground (default BODY2D_HEIGHT_GRAVITY)
    WorldFlags flags;
    WorldMode mode;
    int style_id; // Render style of this world: 0 inherits (the parent world's style, else the global one), else a PostFX world style id (see post_process.h).
    WorldEntry entry; // Whether bodies may move in from, or out to, other worlds (world/world_entry.h; OPEN by default)
    struct Universe *universe; // Owning universe used for world-level context and lifetime.
    Vector2d uni_coords_center; // Mirror of frame.origin_in_parent: the position of local (0,0) in the PARENT world's local lattice units (universe space for a root-level world). After world growth the grid itself may extend to negative local coordinates (see Space2d.grid_origin).
    Matrix2x2 bounds; // Cached ROOT-space AABB of the world's grid rectangle (composed through every ancestor); only meaningful when bounds_valid.
    bool bounds_valid;
    EntityId camera_marker_id; // Entity ID of this world's camera-position marker (a 2D world only), if any.
} World;

// The typed containers, declared here so the checked casts can name them (defined in world2d.h and world3d.h).
struct World2d;
struct World3d;

// Checked casts from the neutral view to a container: the container, or NULL when `world` is NULL or of the other
// kind. A container converts the other way by taking its `base` member.
struct World2d *World_As2d(World *world);
const struct World2d *World_AsConst2d(const World *world);
struct World3d *World_As3d(World *world);
const struct World3d *World_AsConst3d(const World *world);

// Shared tile palette accessors, backed by the data-driven tile catalogue (tile_catalogue.c).
// TilePalette_TypeCount returns the number of palette entries (valid tile_type values are
// 0 .. count-1); TilePalette_ColourForType resolves a tile_type to its fill colour, falling back
// to default_colour for index 0 and any out-of-range index; TilePalette_TextureForType resolves a
// tile_type to its texture handle (INVALID_TEXTURE_ID for index 0, out-of-range, or a type with no
// texture). ColourRgba is in scope via common.h; TextureId via resources/texture_registry.h.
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

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
// How many objects a world holds: a 2D world's entities, a 3D world's bodies (the World Manager's count).
int World_BodyCount(const World *world);
// The 2D bodies of a world as an array (Body2d items): a 2D world's own, or an empty one for a 3D world, which holds
// no 2D bodies (only bodies). For kind-neutral code that visits every 2D body (drawing, shadows, picking) so that it
// need not branch on the kind. The empty array is shared and must not be written to.
const LArray *World_Entities2d(const World *world);
// Whether the worlds' entry rules (world/world_entry.h) let a body of `source_world` move into `destination_world`
// (the body's kind is its world's). A move within one world is always allowed. False sets *out_reason (when given) to a
// short status text. Every move between worlds asks it: World_MoveBody, the portal request and the drags.
bool World_AllowsMoveBetween(const World *source_world, const World *destination_world, const char **out_reason);
// Move an entity or a 3D body to destination_coords (world-local) in destination_world, keeping its id and
// components. Across kinds it changes form: a 2D body moving into a 3D world becomes a 3D body standing there
// (EntityFactory_Body3dParamsOf), and a 3D body moving into a 2D world becomes an entity (EntityFactory_EntityOfBody3d).
// Returns the id, or INVALID_ENTITY_ID (it is left where it was) when refused, including by either world's entry rule
// (World_AllowsMoveBetween). Defined in world2d_entities.c, beside the 2D half of the move.
EntityId World_MoveBody(World *source_world, World *destination_world, EntityId object_id,
                        EntityId destination_parent_id, Vector2d destination_coords);

#endif
