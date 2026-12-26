/**********************************************************************************************
 *
 * SCENE ENTITY CODEC
 *
 * Writes one entity (core physics, shape, flags, sleep state and components) on a single line, and
 * writes a world's sleep persistence (sleep_pairs and noted_gone). The load half parses an entity
 * into a plain record (no side effects, so validation can run it first), then builds and registers
 * it, and re-seeds the world's contact persistence.
 *
 * LOAD RULE: SLEEPING ENTITIES MUST STAY ASLEEP. The build and seed code below must never call
 * Newtonoid_Wake, Newtonoid_WakeQuiet, World2d_AddBody, EntityFactory_*, EntityRegistry_AttachToPendingEntity or
 * World_MoveBody. See the hazard list at the top of scene_load.c.
 *
 * Sleep persistence design: a sleeper is its SLEEPING flag
 * plus zeroed motion, but the wake rules read ContactPersist RECORDS, not entity fields. The
 * records that involve a sleeper are therefore saved as sorted [sidA, sidB, dir_x, dir_y] tuples
 * so a loader can re-seed them and a loaded stack wakes exactly as it would have in play.
 *
 **********************************************************************************************/

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "common/common.h"
#include "entities/entity_flags.h"
#include "entities/entity_registry.h"
#include "entities/prefab_json.h"
#include "math/geometry.h"
#include "physics/newtonoid.h" // NEWTONOID_TIME_TO_SLEEP
#include "memory/cmemory.h"
#include "persistence/collider2d_json.h"
#include "persistence/scene_internal.h"
#include "world/contact_persist.h"
#include "world/matter_entity.h"  // MatterEntity_RefreshMass (a loaded matter entity's inertia)
#include "world/world2d_internal.h" // World2d_AddBodyRestore

//----------------------------------------------------------------------------------
// Entity
//----------------------------------------------------------------------------------

// True when the entity should be written: it is alive (not awaiting a scheduled delete), it is not a transient
// collision marker (EFFECT without CAMERA) and its outline has a valid vertex count.
bool SceneEntityCodec_IsSaved(const Newtonoid2d *entity)
{
    if (!entity || !(entity->status_flags & ENTITY_STATUS_FLAG_ALIVE))
    {
        return false;
    }
    if ((entity->roles & ENTITY_ROLE_EFFECT) && !(entity->roles & ENTITY_ROLE_CAMERA))
    {
        return false;
    }
    int vertex_count = entity->surface.surface_vectors.count;
    return vertex_count >= 3 && vertex_count <= MAX_SHAPE_VERTICES;
}

// Write one entity as a single-line JSON object. `sid` is its saved id and `world_sid` its owning world's.
void SceneEntityCodec_Write(SceneWriteCtx *ctx, const Newtonoid2d *entity, int sid, int world_sid)
{
    const char *names[16];
    (void)world_sid; // The owning world is implied by nesting; kept in the signature for the component hooks.

    SceneWrite_Printf(ctx, "{\"sid\":%d,\"parent\":%d", sid, SceneSid_Of(ctx, entity->parent_id));

    const char *shape_name = ShapeType_ToName(entity->shape_type);
    SceneWrite_Printf(ctx, ",\"shape\":");
    SceneWrite_String(ctx, shape_name ? shape_name : "polygon");

    SceneWrite_Printf(ctx, ",\"pos\":");
    SceneWrite_Vec2(ctx, entity->anchor_position);
    SceneWrite_Printf(ctx, ",\"vel\":");
    SceneWrite_Vec2(ctx, entity->velocity);
    SceneWrite_Printf(ctx, ",\"acc\":");
    SceneWrite_Vec2(ctx, entity->acceleration);
    SceneWrite_Printf(ctx, ",\"rot\":");
    SceneWrite_Float(ctx, entity->rotation);
    SceneWrite_Printf(ctx, ",\"ang_vel\":");
    SceneWrite_Float(ctx, entity->angular_velocity);
    // Height (2.5D): written only for a body off the ground or moving up / down, so ground scenes are unchanged.
    if (entity->z != 0.0f || entity->vz != 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"z\":");
        SceneWrite_Float(ctx, entity->z);
        SceneWrite_Printf(ctx, ",\"vz\":");
        SceneWrite_Float(ctx, entity->vz);
    }
    // Gravity scale: written only when it differs from the default of 1, so ordinary scenes are unchanged.
    if (entity->gravity_scale != 1.0f)
    {
        SceneWrite_Printf(ctx, ",\"gravity_scale\":");
        SceneWrite_Float(ctx, entity->gravity_scale);
    }
    SceneWrite_Printf(ctx, ",\"mass\":");
    SceneWrite_Float(ctx, entity->mass);
    SceneWrite_Printf(ctx, ",\"restitution\":");
    SceneWrite_Float(ctx, entity->restitution);
    SceneWrite_Printf(ctx, ",\"friction\":");
    SceneWrite_Float(ctx, entity->friction);
    SceneWrite_Printf(ctx, ",\"parent_offset\":");
    SceneWrite_Vec2(ctx, entity->parent_offset);
    SceneWrite_Printf(ctx, ",\"line\":");
    SceneWrite_Colour(ctx, entity->line_colour);
    SceneWrite_Printf(ctx, ",\"fill\":");
    SceneWrite_Colour(ctx, entity->fill_colour);
    // Line width: written only when it differs from the default, so ordinary scenes are unchanged.
    if (entity->line_width != OUTLINE_DEFAULT_LINE_WIDTH)
    {
        SceneWrite_Printf(ctx, ",\"line_width\":");
        SceneWrite_Float(ctx, entity->line_width);
    }
    // Emissive: written only when set, so ordinary scenes are unchanged.
    if (entity->emissive != 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"emissive\":");
        SceneWrite_Float(ctx, entity->emissive);
    }

    // Roles, collision mask, capabilities and constraints as the same lower-case names the prefabs use.
    size_t count = EntityRoleFlags_ToNames(entity->roles, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"roles\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityRoleFlags_ToNames(entity->collision_role_mask, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"collides_with\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityCapabilityFlags_ToNames(entity->capabilities, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"capabilities\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityConstraintFlags_ToNames(entity->constraints, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"constraints\":");
    SceneWrite_NameArray(ctx, names, count);

    SceneWrite_Printf(ctx, ",\"visible\":%s,\"selectable\":%s",
                      (entity->status_flags & ENTITY_STATUS_FLAG_VISIBLE) ? "true" : "false",
                      (entity->status_flags & ENTITY_STATUS_FLAG_SELECTABLE) ? "true" : "false");

    // Sleep state. "woken" is the pending loud-wake wave (wake rule D) and must survive so the first wake pass
    // after a load still releases what rests on the body. A sleeper's timer is set by Newtonoid_Sleep on load, so
    // sleep_timer is written for awake bodies only (it carries accrued quiet time and the sleep-onset hold).
    if (entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING)
    {
        SceneWrite_Printf(ctx, ",\"sleeping\":true");
    }
    else if (entity->sleep_timer > 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"sleep_timer\":");
        SceneWrite_Float(ctx, entity->sleep_timer);
    }
    if (entity->status_flags & ENTITY_STATUS_FLAG_WOKEN)
    {
        SceneWrite_Printf(ctx, ",\"woken\":true");
    }

    // The outline is the only shape source (gears, rotors and edited shapes cannot be rebuilt from a preset).
    SceneWrite_Printf(ctx, ",\"vertices\":[");
    const LArray *vertices = &entity->surface.surface_vectors;
    for (int i = 0; i < vertices->count; i++)
    {
        const Vector2d *vertex = (const Vector2d *)LArray_Get((LArray *)vertices, i);
        SceneWrite_Printf(ctx, i > 0 ? "," : "");
        SceneWrite_Vec2(ctx, vertex ? *vertex : (Vector2d){0.0f, 0.0f});
    }
    SceneWrite_Printf(ctx, "]");

    // Collider pieces: only an edited (custom) collider is written; otherwise the loader fits them from the outline.
    Collider2dJson_WriteScene(ctx, &entity->collider);
    // Components (portal, rotor, gear, relation, health, sprite, damage, projectile, launcher, extrusion).
    SceneComponentCodec_Write(ctx, entity->id);
    SceneWrite_Printf(ctx, "}");
}

//----------------------------------------------------------------------------------
// Sleep persistence
//----------------------------------------------------------------------------------

// One saved contact record between two saved entities, ends in ascending sid order.
typedef struct SceneSleepPair
{
    int sid_a, sid_b;
    int8_t dir_x, dir_y; // Normal from a to b, quantised (n * 127), sign-corrected for the sid order.
} SceneSleepPair;

// Sort order: by sid_a then sid_b (a pair appears once, so this is a total order).
static int SceneSleepPair_Compare(const void *x, const void *y)
{
    const SceneSleepPair *a = (const SceneSleepPair *)x;
    const SceneSleepPair *b = (const SceneSleepPair *)y;
    if (a->sid_a != b->sid_a)
    {
        return a->sid_a < b->sid_a ? -1 : 1;
    }
    return (a->sid_b > b->sid_b) - (a->sid_b < b->sid_b);
}

// Ascending int order for the noted_gone list.
static int SceneInt_Compare(const void *x, const void *y)
{
    int a = *(const int *)x, b = *(const int *)y;
    return (a > b) - (a < b);
}

// True when `id` is a saved entity owned by the world with sid `world_sid`.
static bool SceneSleep_IsSavedEntityOf(const SceneWriteCtx *ctx, EntityId id, int world_sid)
{
    const SceneSidEntry *entry = SceneSid_Find(ctx, id);
    return entry && entry->entity && entry->world_sid == world_sid;
}

// True when the id names a saved entity that is currently asleep.
static bool SceneSleep_IsSleeping(const SceneWriteCtx *ctx, EntityId id)
{
    const SceneSidEntry *entry = SceneSid_Find(ctx, id);
    return entry && entry->entity && (entry->entity->status_flags & ENTITY_STATUS_FLAG_SLEEPING);
}

// Write ,"sleep_pairs":[...],"noted_gone":[...] for a world.
// sleep_pairs: every live ContactPersist record with a sleeping end and both ends saved in this world, stored as
// [min sid, max sid, dir_x, dir_y] and sorted, because the hash table's iteration order is not deterministic and
// two saves of the same scene must be byte-identical. noted_gone: the pending NoteGone ids (a deliberate loss such
// as a drag that has not been swept yet), filtered to saved entities of this world, sorted and de-duplicated.
void SceneEntityCodec_WriteSleepState(SceneWriteCtx *ctx, World *world, int world_sid)
{
    // A 3D world has no contact persistence (its sleep is the bodies' own), so it writes the same empty lists a world
    // with no sleepers does: the file shape is the same for every world.
    World2d *world_2d = World_As2d(world);
    ContactPersist no_persist = {0};
    ContactPersist *persist = world_2d ? &world_2d->contact_persist : &no_persist;

    // ---- sleep_pairs ----
    SceneSleepPair *pairs = NULL;
    int pair_count = 0;
    if (persist->records && persist->count > 0)
    {
        pairs = (SceneSleepPair *)TryAllocateBytes(sizeof(SceneSleepPair) * (size_t)persist->count);
        if (!pairs)
        {
            SceneWrite_Fail(ctx, "Out of memory while saving sleep pairs");
            return;
        }
        for (int i = 0; i < persist->capacity && pair_count < persist->count; i++)
        {
            const PersistRecord *record = &persist->records[i];
            // Live = USED and neither a deleted slot nor an expired record waiting for delivery.
            if (!(record->flags & PERSIST_FLAG_USED) || (record->flags & (PERSIST_FLAG_TOMB | PERSIST_FLAG_PENDING_GONE)))
            {
                continue;
            }
            if (!SceneSleep_IsSleeping(ctx, record->id_a) && !SceneSleep_IsSleeping(ctx, record->id_b))
            {
                continue; // Awake-awake pairs are not needed by any wake rule.
            }
            if (!SceneSleep_IsSavedEntityOf(ctx, record->id_a, world_sid) ||
                !SceneSleep_IsSavedEntityOf(ctx, record->id_b, world_sid))
            {
                continue;
            }
            SceneSleepPair pair = {SceneSid_Of(ctx, record->id_a), SceneSid_Of(ctx, record->id_b), record->dir_x,
                                   record->dir_y};
            // The record is canonical in EntityId order; saved ids can order differently. Swapping the ends flips
            // the A->B normal. The quantised range is -127..127, so negating never overflows an int8.
            if (pair.sid_a > pair.sid_b)
            {
                int swap = pair.sid_a;
                pair.sid_a = pair.sid_b;
                pair.sid_b = swap;
                pair.dir_x = (int8_t)-pair.dir_x;
                pair.dir_y = (int8_t)-pair.dir_y;
            }
            pairs[pair_count++] = pair;
        }
        qsort(pairs, (size_t)pair_count, sizeof(SceneSleepPair), SceneSleepPair_Compare);
    }

    SceneWrite_Printf(ctx, ",\n\"sleep_pairs\":[");
    for (int i = 0; i < pair_count; i++)
    {
        SceneWrite_Printf(ctx, "%s[%d,%d,%d,%d]", i > 0 ? "," : "", pairs[i].sid_a, pairs[i].sid_b,
                          (int)pairs[i].dir_x, (int)pairs[i].dir_y);
    }
    SceneWrite_Printf(ctx, "]");
    ctx->sleep_pair_total += pair_count;
    if (pairs)
    {
        Deallocate((void **)&pairs, sizeof(SceneSleepPair) * (size_t)persist->count);
    }

    // ---- noted_gone ----
    int gone_total = persist->gone_count;
    int *gone_sids = NULL;
    int gone_written = 0;
    if (gone_total > 0)
    {
        gone_sids = (int *)TryAllocateBytes(sizeof(int) * (size_t)gone_total);
        if (!gone_sids)
        {
            SceneWrite_Fail(ctx, "Out of memory while saving noted ids");
            return;
        }
        const EntityId *list = ContactPersist_GoneList(persist);
        for (int i = 0; i < gone_total; i++)
        {
            if (SceneSleep_IsSavedEntityOf(ctx, list[i], world_sid))
            {
                gone_sids[gone_written++] = SceneSid_Of(ctx, list[i]);
            }
        }
        qsort(gone_sids, (size_t)gone_written, sizeof(int), SceneInt_Compare);
    }

    SceneWrite_Printf(ctx, ",\n\"noted_gone\":[");
    int last_written = 0;
    bool first = true;
    for (int i = 0; i < gone_written; i++)
    {
        if (gone_sids[i] == last_written)
        {
            continue; // De-duplicate (sids start at 1, so 0 is a safe "nothing yet" marker).
        }
        SceneWrite_Printf(ctx, first ? "%d" : ",%d", gone_sids[i]);
        last_written = gone_sids[i];
        first = false;
    }
    SceneWrite_Printf(ctx, "]\n");
    if (gone_sids)
    {
        Deallocate((void **)&gone_sids, sizeof(int) * (size_t)gone_total);
    }
}

//----------------------------------------------------------------------------------
// Loading: parse
//----------------------------------------------------------------------------------


// Parse one entity object into a plain record. Touches no live state. Unknown flag names and shape names only
// warn; wrong types, non-finite numbers and a bad vertex list reject the file.
bool SceneEntityCodec_Parse(SceneLoadCtx *ctx, const cJSON *json, SceneEntityRecord *out)
{
    memset(out, 0, sizeof *out);
    if (!cJSON_IsObject(json))
    {
        return SceneLoad_Fail(ctx, "An entity entry is not an object");
    }

    int unknown = 0;
    unsigned roles = 0u, collides_with = 0u, capabilities = 0u, constraints = 0u;
    bool ok = SceneJson_Item(json, "sid") != NULL;
    ok = ok && SceneJson_Int(json, "sid", &out->sid, 0, 1, SCENE_MAX_SID);
    ok = ok && SceneJson_Int(json, "parent", &out->parent_sid, 0, 0, SCENE_MAX_SID);
    ok = ok && SceneJson_Item(json, "pos") != NULL;
    ok = ok && SceneJson_Vec2(json, "pos", &out->position, ZERO_VECTOR_2D);
    ok = ok && SceneJson_Vec2(json, "vel", &out->velocity, ZERO_VECTOR_2D);
    ok = ok && SceneJson_Vec2(json, "acc", &out->acceleration, ZERO_VECTOR_2D);
    ok = ok && SceneJson_Vec2(json, "parent_offset", &out->parent_offset, ZERO_VECTOR_2D);
    ok = ok && SceneJson_Float(json, "rot", &out->rotation, 0.0f);
    ok = ok && SceneJson_Float(json, "ang_vel", &out->angular_velocity, 0.0f);
    ok = ok && SceneJson_Float(json, "z", &out->z, 0.0f);   // absent = on the ground (older files)
    ok = ok && SceneJson_Float(json, "vz", &out->vz, 0.0f);
    ok = ok && SceneJson_Float(json, "gravity_scale", &out->gravity_scale, 1.0f); // absent = full gravity
    ok = ok && SceneJson_Float(json, "mass", &out->mass, 1.0f);
    ok = ok && SceneJson_Float(json, "restitution", &out->restitution, 0.5f);
    ok = ok && SceneJson_Float(json, "friction", &out->friction, 0.5f);
    ok = ok && SceneJson_Float(json, "sleep_timer", &out->sleep_timer, 0.0f);
    ok = ok && SceneJson_Colour(json, "line", &out->line_colour, COLOUR_LINE_DEFAULT);
    ok = ok && SceneJson_Colour(json, "fill", &out->fill_colour, COLOUR_FILL_DEFAULT);
    ok = ok && SceneJson_Float(json, "line_width", &out->line_width, OUTLINE_DEFAULT_LINE_WIDTH); // absent = hairline
    ok = ok && SceneJson_Float(json, "emissive", &out->emissive, 0.0f); // absent = lit as usual
    ok = ok && SceneJson_Flags(json, "roles", SceneFlag_Role, ENTITY_ROLE_NEWTONOID, &roles, &unknown);
    ok = ok && SceneJson_Flags(json, "collides_with", SceneFlag_Role, ENTITY_DEFAULT_COLLISION_ROLE_MASK,
                               &collides_with, &unknown);
    ok = ok && SceneJson_Flags(json, "capabilities", SceneFlag_Capability, 0u, &capabilities, &unknown);
    ok = ok && SceneJson_Flags(json, "constraints", SceneFlag_Constraint, 0u, &constraints, &unknown);
    ok = ok && SceneJson_Bool(json, "visible", &out->visible, true);
    ok = ok && SceneJson_Bool(json, "selectable", &out->selectable, true);
    ok = ok && SceneJson_Bool(json, "sleeping", &out->sleeping, false);
    ok = ok && SceneJson_Bool(json, "woken", &out->woken, false);
    if (!ok || out->mass < 0.0f || out->restitution < 0.0f || out->friction < 0.0f)
    {
        return SceneLoad_Fail(ctx, "Entity %d has a missing or invalid field", out->sid);
    }
    out->roles = (EntityRoleFlags)roles;
    out->collides_with = (EntityRoleFlags)collides_with;
    out->capabilities = (EntityCapabilityFlags)capabilities;
    out->constraints = (EntityConstraintFlags)constraints;
    if (unknown > 0)
    {
        SceneLoad_Warn(ctx, "Entity %d has %d unknown flag name(s)", out->sid, unknown);
    }

    // Shape name: unknown or absent falls back to a plain polygon (the vertices define the real shape).
    const char *shape_name = SceneJson_String(json, "shape");
    out->shape = SHAPE_POLYGON;
    if (shape_name && !ShapeType_FromName(shape_name, &out->shape))
    {
        SceneLoad_Warn(ctx, "Entity %d has unknown shape '%s'", out->sid, shape_name);
        out->shape = SHAPE_POLYGON;
    }

    // Outline: 3..MAX_SHAPE_VERTICES finite points.
    const cJSON *vertices = SceneJson_Item(json, "vertices");
    int vertex_count = cJSON_IsArray(vertices) ? cJSON_GetArraySize(vertices) : 0;
    if (vertex_count < 3 || vertex_count > MAX_SHAPE_VERTICES)
    {
        return SceneLoad_Fail(ctx, "Entity %d has %d vertices (3 to %d expected)", out->sid, vertex_count,
                              MAX_SHAPE_VERTICES);
    }
    for (int i = 0; i < vertex_count; i++)
    {
        if (!SceneJson_ReadVec2(cJSON_GetArrayItem(vertices, i), &out->vertices[i]))
        {
            return SceneLoad_Fail(ctx, "Entity %d has a malformed vertex", out->sid);
        }
    }
    out->vertex_count = vertex_count;
    // Optional collider pieces: absent = fitted from the outline at build time (older files).
    const cJSON *pieces = SceneJson_Item(json, "pieces");
    if (pieces)
    {
        if (!Collider2dJson_Parse(pieces, &out->collider))
        {
            return SceneLoad_Fail(ctx, "Entity %d has an invalid collider piece list", out->sid);
        }
        out->has_pieces = true;
    }

    return SceneComponentCodec_Parse(ctx, SceneJson_Item(json, "components"), &out->components);
}

//----------------------------------------------------------------------------------
// Loading: build and register
//----------------------------------------------------------------------------------

// Build an entity from a parsed record and register it in `world` exactly as saved.
// Order matters, because a sleeper must come through untouched:
//   1. Newtonoid_Make from the saved outline, then overwrite every saved field. Newtonoid_ConfigureMetadata is
//      NOT used (it ORs the default VISIBLE/SELECTABLE bits into the status flags).
//   2. Newtonoid_RefreshMassProperties for EVERY entity. Newtonoid_Integrate never recomputes inverse mass or inertia for a
//      sleeper, and BuildNewtonoid2d ignores PINNED/STATIC, so without this a sleeping rotor or pinned body would be
//      classified wrongly by the wake rules.
//   3. Components are attached BEFORE registration so no lifecycle hook (auto-spin seeding, PINNED, portal mask) runs.
//   4. Newtonoid_Sleep runs LAST for sleepers (it zeroes velocity, momentum and spin, and sets the timer).
//   5. World2d_AddBodyRestore registers without the quiet wake that World2d_AddBody performs.
bool SceneEntityCodec_Build(SceneLoadCtx *ctx, World2d *world, EntityId parent_id, EntityId id,
                            SceneEntityRecord *record)
{
    // The entity owns this outline array from here on (Newtonoid_Make takes it and frees it on failure).
    Surface2d surface = {0};
    surface.surface_vectors = MakeLArray(record->vertex_count, sizeof(Vector2d));
    bool outline_ok = surface.surface_vectors.items != NULL;
    for (int i = 0; outline_ok && i < record->vertex_count; i++)
    {
        outline_ok = LArray_Push(&surface.surface_vectors, &record->vertices[i]);
    }
    if (!outline_ok)
    {
        ClearLArray(&surface.surface_vectors);
        SceneLoad_Warn(ctx, "Entity %d: out of memory building its outline", record->sid);
        EntityRegistry_ReleaseId(id);
        return false;
    }

    Newtonoid2d entity = Newtonoid_Make(record->mass, record->position, record->velocity, record->acceleration,
                                           surface);
    if (entity.surface.surface_vectors.count < 3)
    {
        SceneLoad_Warn(ctx, "Entity %d could not be created from its outline", record->sid);
        EntityRegistry_ReleaseId(id);
        return false;
    }

    // Saved physical state.
    entity.shape_type = record->shape;
    // Saved (custom) collider pieces replace the fitted ones; the rebuild then recomputes the bounds and inertia from
    // them (a custom collider is not refitted). Without them the pieces stay as fitted from the outline.
    if (record->has_pieces)
    {
        entity.collider = record->collider;
    }
    Newtonoid_RebuildGeometry(&entity); // Also refits for the saved shape_type (rotor blades) when not custom
    entity.rotation = record->rotation;
    entity.angular_velocity = record->angular_velocity;
    entity.z = fmaxf(record->z, 0.0f); // A body below the ground is placed on it
    entity.vz = record->vz;
    entity.gravity_scale = record->gravity_scale;
    Newtonoid_ConfigureRestitution(&entity, record->restitution);
    Newtonoid_ConfigureFriction(&entity, record->friction);
    entity.parent_offset = record->parent_offset;
    entity.line_colour = record->line_colour;
    entity.fill_colour = record->fill_colour;
    entity.line_width = Newtonoid_ClampLineWidth(record->line_width);
    entity.emissive = Newtonoid_ClampEmissive(record->emissive);
    entity.roles = record->roles;
    entity.collision_role_mask = record->collides_with;
    entity.capabilities = record->capabilities;
    entity.constraints = record->constraints;
    Newtonoid_SyncRotation(&entity);
    Newtonoid_RefreshMassProperties(&entity);

    // Status flags are assigned directly: ALIVE plus whatever was saved. SLEEPING is added by Newtonoid_Sleep below.
    entity.status_flags = ENTITY_STATUS_FLAG_ALIVE;
    if (record->visible)
    {
        entity.status_flags |= ENTITY_STATUS_FLAG_VISIBLE;
    }
    if (record->selectable)
    {
        entity.status_flags |= ENTITY_STATUS_FLAG_SELECTABLE;
    }
    if (record->woken)
    {
        entity.status_flags |= ENTITY_STATUS_FLAG_WOKEN; // The pending loud-wake wave (rule D) survives the load.
    }
    if (!record->sleeping)
    {
        // Awake bodies keep their accrued quiet time (clamped so a damaged value cannot sleep them instantly);
        // Newtonoid_Integrate recomputes momentum from velocity each step, so seed it the same way here.
        // The upper bound is the largest float strictly below the shared sleep threshold (the engine sleeps a body
        // when its timer reaches it), so every timer that could be saved from an awake body, e.g. 0.2999, survives
        // the round trip unchanged and the self-check cannot differ.
        entity.sleep_timer = fminf(fmaxf(record->sleep_timer, 0.0f), nextafterf(NEWTONOID_TIME_TO_SLEEP, 0.0f));
        entity.momentum = (Vector2d){entity.mass * entity.velocity.x, entity.mass * entity.velocity.y};
    }

    // A rotated body needs its world-space bounds refreshed (creation computed them for rotation 0).
    if (entity.rotation != 0.0f)
    {
        Vector2d scratch[MAX_SHAPE_VERTICES];
        Newtonoid_UpdateBounds(&entity, scratch);
    }

    // Components first, registration second (see the function header).
    entity.id = id;
    SceneComponentCodec_Attach(ctx, id, &record->components);
    // A matter entity's turning resistance comes from its cells' densities, which the saved collider does not carry.
    if (EntityRegistry_GetMatter(id))
    {
        MatterEntity_RefreshMass(&entity);
    }

    if (record->sleeping)
    {
        Newtonoid_Sleep(&entity); // LAST: sets SLEEPING and zeroes velocity, momentum and spin.
    }

    if (World2d_AddBodyRestore(world, &entity, parent_id) == INVALID_ENTITY_ID)
    {
        // Not registered: free the outline and release the id (which also removes the attached components).
        ClearLArray(&entity.surface.surface_vectors);
        EntityRegistry_ReleaseId(id);
        SceneLoad_Warn(ctx, "Entity %d could not be placed in its world and was dropped", record->sid);
        return false;
    }
    if (record->sleeping)
    {
        ctx->sleeping_loaded++;
    }
    return true;
}

//----------------------------------------------------------------------------------
// Loading: sleep persistence
//----------------------------------------------------------------------------------

// Re-create a world's sleep records. Each sleep_pairs entry [sidA, sidB, dir_x, dir_y] becomes a ContactPersist
// record through ContactPersist_Touch (which canonicalises the id order and flips the normal itself), so rule B
// does not read the existing contacts of a sleeping pile as NEW, and rule D can release a stack from below.
// noted_gone ids are then replayed with ContactPersist_NoteGone so a deliberate loss still releases what rests on
// the body. This is the one permitted NoteGone call on the load path. A seeding failure is a counted warning.
void SceneEntityCodec_SeedSleepState(SceneLoadCtx *ctx, World2d *world, const cJSON *world_json)
{
    ContactPersist *persist = &world->contact_persist;
    const cJSON *pairs = SceneJson_Item(world_json, "sleep_pairs");
    int pair_total = cJSON_IsArray(pairs) ? cJSON_GetArraySize(pairs) : 0;

    if (pair_total > 0 && !ContactPersist_Reserve(persist, pair_total))
    {
        SceneLoad_Warn(ctx, "Could not reserve %d sleep records; some may not be seeded", pair_total);
    }

    int failed_before = ctx->pairs_failed;
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, pairs)
    {
        int values[4] = {0, 0, 0, 0};
        bool well_formed = cJSON_GetArraySize(entry) == 4;
        for (int i = 0; well_formed && i < 4; i++)
        {
            const cJSON *item = cJSON_GetArrayItem(entry, i);
            well_formed = cJSON_IsNumber(item);
            values[i] = well_formed ? item->valueint : 0;
        }
        EntityId a = well_formed ? SceneLoad_IdOfSid(ctx, values[0]) : INVALID_ENTITY_ID;
        EntityId b = well_formed ? SceneLoad_IdOfSid(ctx, values[1]) : INVALID_ENTITY_ID;
        if (a == INVALID_ENTITY_ID || b == INVALID_ENTITY_ID || a == b)
        {
            ctx->pairs_failed++;
            continue;
        }

        // The writer stores the quantised normal (n * 127); dividing by 127 and re-quantising returns the same int8.
        ContactPersist_Touch(persist, a, b, (float)values[2] / 127.0f, (float)values[3] / 127.0f);

        // Touch cannot report a failed insert (full table, allocation failure), so confirm the record exists.
        EntityId low = a, high = b;
        ContactPersist_Canon(&low, &high, NULL, NULL);
        if (ContactPersist_Find(persist, low, high) < 0)
        {
            ctx->pairs_failed++;
            continue;
        }
        ctx->pairs_seeded++;
    }

    const cJSON *noted = SceneJson_Item(world_json, "noted_gone");
    cJSON_ArrayForEach(entry, noted)
    {
        EntityId id = cJSON_IsNumber(entry) ? SceneLoad_IdOfSid(ctx, entry->valueint) : INVALID_ENTITY_ID;
        ContactPersist_NoteGone(persist, id); // Ignores INVALID_ENTITY_ID.
    }

    if (ctx->pairs_failed > failed_before)
    {
        SceneLoad_Warn(ctx, "%d sleep record(s) could not be seeded in one world", ctx->pairs_failed - failed_before);
    }
}
