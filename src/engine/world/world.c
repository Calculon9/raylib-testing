/**********************************************************************************************
 *
 * WORLD (kind-neutral part)
 *
 * What every world has whatever its kind: the flag and mode names, the checked casts from World to its container, the
 * creation and release of the shared part (World_InitCommon, World_ReleaseCommon), destruction by kind, and the
 * transforms from a world to the screen. The 2D container is in world2d.c, the 3D container in world3d.c.
 *
 **********************************************************************************************/
#include "common/common.h"
#include "common/flag_names.h" // FlagName tables
#include "world/world.h"
#include "world/world2d_internal.h"
#include "world/universe.h"
#include "world/world2d.h"
#include "world/world3d.h" // World3d_Destroy, World3d_LocalToRootMatrix
#include "entities/entity_registry.h"
#include "system/job_system.h" // InitJobSystem

// Default restitution of a world's container (its walls and solid cells). See World_InitCommon.
#define WORLD_CONTAINER_DEFAULT_RESTITUTION 0.4f
// World flag and world mode name tables: single source for both directions (scene saves).
static const FlagName s_world_flag_names[] = {
    {"visible", WORLD_FLAG_VISIBLE},
    {"draggable", WORLD_FLAG_DRAGGABLE}};

static const FlagName s_world_mode_names[] = {
    {"paused", PAUSED},
    {"editing", EDITING},
    {"running", RUNNING}};

// Write the name of every WorldFlags bit set into out_names (at most capacity); returns the count written.
size_t WorldFlags_ToNames(WorldFlags flags, const char **out_names, size_t capacity)
{
    return FlagNames_Collect(s_world_flag_names, sizeof s_world_flag_names / sizeof s_world_flag_names[0],
                             (int)flags, out_names, capacity);
}

// Look up one WorldFlags name (lower-case). Returns false when unknown.
bool WorldFlag_FromName(const char *lower_name, WorldFlags *out_bit)
{
    int bit = 0;
    if (!out_bit || !FlagNames_Find(s_world_flag_names, sizeof s_world_flag_names / sizeof s_world_flag_names[0], lower_name, &bit))
    {
        return false;
    }
    *out_bit = (WorldFlags)bit;
    return true;
}

// Name of a WorldMode, or NULL when out of range.
const char *WorldMode_ToName(WorldMode mode)
{
    return FlagNames_NameOf(s_world_mode_names, sizeof s_world_mode_names / sizeof s_world_mode_names[0], (int)mode);
}

// WorldMode from a lower-case name. Returns false (leaving *out_mode untouched) when unknown.
bool WorldMode_FromName(const char *lower_name, WorldMode *out_mode)
{
    int value = 0;
    if (!out_mode || !FlagNames_Find(s_world_mode_names, sizeof s_world_mode_names / sizeof s_world_mode_names[0], lower_name, &value))
    {
        return false;
    }
    *out_mode = (WorldMode)value;
    return true;
}

// Compose the world-local, universe-camera, and viewport transforms for rendering.
Matrix3x3 ResolveWorldToPixelMatrix(const World *world, const Camera2d *universe_camera)
{
    if (!world || !universe_camera)
    {
        return IDENTITY_MATRIX_3x3;
    }

    // Compose the viewport, camera, and supplied world-local transform.
    Matrix3x3 camera_to_pixel = MatrixMultiply_3x3_3x3(
        game_viewport.tunnel.source_to_dest_mtx,
        universe_camera->tunnel.source_to_dest_mtx);
    return MatrixMultiply_3x3_3x3(camera_to_pixel, world->tunnel.source_to_dest_mtx);
}

// The pixel-space column for one world-local unit of height (see world_internal.h).
Vector3d ResolveWorldHeightColumn(const World *world, const Camera2d *universe_camera)
{
    if (!world || !universe_camera)
    {
        return (Vector3d){0.0f, 0.0f, 0.0f};
    }

    Vector3d per_view_unit = Camera_GetHeightColumn(universe_camera, game_viewport.tunnel.source_to_dest_mtx);
    // View units per world-local unit: the camera zoom (view units per universe unit) times how many universe
    // units one local unit spans (the length of the world's local-to-root x basis).
    const Matrix3x3 *to_root = &world->tunnel.source_to_dest_mtx;
    // Deliberately the plain |u|: World3d_LocalToRootMatrix multiplies this by a 3D world's scale_z, but the 2D view
    // draws no 3D bodies, so a 3D world's z multiplier and origin never apply here.
    float local_scale = sqrtf((to_root->col1.x * to_root->col1.x) + (to_root->col1.y * to_root->col1.y));
    float scale = universe_camera->zoom * local_scale;
    return (Vector3d){per_view_unit.x * scale, per_view_unit.y * scale, per_view_unit.z * scale};
}

// The root height of the plane a pointer on this world lies on (see world_internal.h).
float ResolveWorldFloorHeight(const World *world, const Camera2d *universe_camera)
{
    // Only a 3D world has a z origin, and only the tilted 3D view shows it; everywhere else the ground (z = 0) is right.
    if (!world || world->kind != WORLD_KIND_3D || !Camera_IsTilted3dView(universe_camera))
    {
        return 0.0f;
    }
    return World_LocalToRootMatrix(world).col4.z;
}
// Invert the world-to-pixel transform for screen-to-world input conversion.
Matrix3x3 ResolvePixelToWorldMatrix(const World *world, const Camera2d *universe_camera)
{
    return MatrixInvert_3x3(ResolveWorldToPixelMatrix(world, universe_camera));
}

// The 2D container of `world`, or NULL when it is NULL or not a 2D world. Safe because World is the first member of World2d.
World2d *World_As2d(World *world)
{
    return (world && world->kind == WORLD_KIND_2D) ? (World2d *)world : NULL;
}

// Const form of World_As2d.
const World2d *World_AsConst2d(const World *world)
{
    return (world && world->kind == WORLD_KIND_2D) ? (const World2d *)world : NULL;
}

// The 3D container of `world`, or NULL when it is NULL or not a 3D world. Safe because World is the first member of World3d.
World3d *World_As3d(World *world)
{
    return (world && world->kind == WORLD_KIND_3D) ? (World3d *)world : NULL;
}

// Const form of World_As3d.
const World3d *World_AsConst3d(const World *world)
{
    return (world && world->kind == WORLD_KIND_3D) ? (const World3d *)world : NULL;
}

// The 2D bodies of a world, or a shared empty array for a 3D world (see world.h).
const LArray *World_Entities2d(const World *world)
{
    static const LArray s_no_entities = {0}; // Never written: a 3D world holds no 2D bodies
    const World2d *world_2d = World_AsConst2d(world);
    return world_2d ? &world_2d->bodies : &s_no_entities;
}

// Entry rules between two worlds (see world.h); a body's kind is its world's kind.
bool World_AllowsMoveBetween(const World *source_world, const World *destination_world, const char **out_reason)
{
    if (out_reason)
    {
        *out_reason = NULL;
    }
    if (!source_world || !destination_world || source_world == destination_world)
    {
        return true; // Nothing crosses an edge (a missing world is refused by the move itself)
    }
    return WorldEntry_AllowsMove(source_world->entry, source_world->kind, destination_world->entry,
                                 destination_world->kind, out_reason);
}
// Initialise the kind-neutral part of a new world: the grid, the world's own entity id (registered, tagged as a world
// and parented in the world tree), gravity, flags and the container's material. The caller (World2d_Create or
// World3d_Create) then builds its own state. On failure nothing is kept.
bool World_InitCommon(World *out_world, WorldKind kind, GridSpace2d space_obj, float gravity, struct Universe *universe,
                      EntityId parent_world_id)
{
    if (!out_world || !universe)
    {
        LOG_ERROR("Cannot create world without output storage and a universe owner.\n");
        return false;
    }

    out_world->grid_space = space_obj;
    // The container (world walls, and solid cells, which share its friction and restitution) gets a lower default
    // bounce than entities. Contact restitution is the geometric mean of both bodies, so a 0.9 entity
    // against a 0.4 wall bounces at about sqrt(0.9 * 0.4) = 0.6. That matches how bodies settled
    // before the iterative solver; the value stays user-editable per world in the state manager.
    Body2d_ConfigureRestitution(&out_world->grid_space.object, WORLD_CONTAINER_DEFAULT_RESTITUTION);
    out_world->gravity = gravity;
    out_world->height_gravity = BODY2D_HEIGHT_GRAVITY; // Airborne bodies fall back down unless the world says otherwise
    out_world->universe = universe;
    out_world->flags = WORLD_FLAG_VISIBLE | WORLD_FLAG_DRAGGABLE;
    out_world->style_id = 0; // Inherit the parent's (or the global) render style
    out_world->entry = WORLD_ENTRY_OPEN; // Bodies may move in and out (the behaviour before entry rules existed)
    out_world->kind = kind;
    out_world->grid_space.object.id = EntityRegistry_AllocateId();

    if (out_world->grid_space.object.id == INVALID_ENTITY_ID)
    {
        LOG_ERROR("Cannot create world: entity ID allocation failed.\n");
        return false;
    }
    // Register the world entity in the entity registry.
    if (!EntityRegistry_SetLocation(out_world->grid_space.object.id, out_world->grid_space.object.id, -1))
    {
        EntityRegistry_ReleaseId(out_world->grid_space.object.id);
        LOG_ERROR("Cannot create world: entity location registration failed.\n");
        return false;
    }

    // Ancestry wiring: every frame-bearing node links to its parent via parent_id so a single
    // uniform upward walk reaches the tree root. The universe's root_world is that root, so a
    // nested world's parent is the root world's id, while the root world itself terminates the
    // chain with INVALID_ENTITY_ID. A world hosted inside another world names that world instead
    // (parent_world_id); this field is the single source of truth for the world hierarchy. (A world
    // body's parent_id has no physics/render side effect: all parent_id consumers iterate
    // world->bodies, which never contains a world body.)
    bool is_root_world = (out_world == &universe->root_world.base);
    out_world->grid_space.object.parent_id =
        is_root_world ? INVALID_ENTITY_ID
                      : (parent_world_id != INVALID_ENTITY_ID ? parent_world_id : universe->root_world.base.grid_space.object.id);

    // Tag the world id as a WORLD node so ancestry/UI can classify it (worlds and plain
    // entities are otherwise indistinguishable via EntityRegistry_GetEntity). Presence is the
    // signal; the tag stores no world state. A failure here is non-fatal to world creation.
    WorldComponent world_tag = {0};
    if (!EntityRegistry_AttachWorld(out_world->grid_space.object.id, &world_tag))
    {
        LOG_WARN("World %d: WorldComponent tag attach failed; ancestry classification degraded.\n",
                 out_world->grid_space.object.id);
    }
    InitJobSystem(256);
    return true;
}

// Undo World_InitCommon after a later step of creation failed: release the world's id. (The registry entry goes with it.)
void World_ReleaseCommon(World *world)
{
    if (world && world->grid_space.object.id != INVALID_ENTITY_ID)
    {
        EntityRegistry_ReleaseId(world->grid_space.object.id);
        world->grid_space.object.id = INVALID_ENTITY_ID;
    }
}

// Release everything a world owns and clear it, whatever its kind.
void World_Destroy(World *world)
{
    if (!world)
    {
        return;
    }
    if (world->kind == WORLD_KIND_3D)
    {
        World3d_Destroy((World3d *)world);
    }
    else
    {
        World2d_Destroy((World2d *)world);
    }
}