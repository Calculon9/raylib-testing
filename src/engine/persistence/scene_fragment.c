/**********************************************************************************************
 *
 * SCENE FRAGMENT (implementation)
 *
 * Copy writes the selected bodies with the scene codecs (SceneBody2dCodec_Write, SceneBody3dCodec_WriteBody) into a
 * small sid table of their own, so a reference to a body outside the copy has no sid and is written as 0. Paste follows
 * the load's order (scene_load.c): allocate every live id first, so references between pasted bodies remap whatever
 * their order, then parse and build each record with the load's own builders. See persistence/scene_fragment.h.
 *
 **********************************************************************************************/
#include "persistence/scene_fragment.h"
#include <string.h>
#include "common/log.h"
#include "entities/entity_registry.h"
#include "memory/cmemory.h"
#include "persistence/scene_internal.h"
#include "system/clipboard.h"
#include "world/universe.h"
#include "world/world3d.h"
#define SCENE_FRAGMENT_VERSION 1
//----------------------------------------------------------------------------------
// Copy
//----------------------------------------------------------------------------------
// True when the body may be copied as a 2D entity: saved by a scene (alive, a real outline) and not a camera marker.
static bool IsCopyable2d(const Body2d *entity)
{
    return SceneBody2dCodec_IsSaved(entity) && !(entity->roles & ENTITY_ROLE_CAMERA);
}
int SceneFragment_CopyToClipboard(const EntityId *ids, int count)
{
    if (!ids || count <= 0)
    {
        return 0;
    }
    const size_t table_bytes = sizeof(SceneSidEntry) * ((size_t)ENTITY_ID_INDEX_MASK + 1u);
    EntityId *list = (EntityId *)TryAllocateBytes(sizeof(EntityId) * (size_t)count); // Unique ids: 2D first, then 3D
    SceneWriteCtx ctx = {0};
    ctx.to_memory = true;
    ctx.sid_table = (SceneSidEntry *)TryAllocateBytes(table_bytes);
    if (!list || !ctx.sid_table)
    {
        Deallocate((void **)&list, sizeof(EntityId) * (size_t)count);
        Deallocate((void **)&ctx.sid_table, table_bytes);
        return 0;
    }
    // Give every copied body a sid (2D entities first, then 3D bodies; a repeated id is taken once) and sum the
    // positions for the anchor. Only these bodies are in the table, which is what makes outside references write as 0.
    int next_sid = 1;
    int count_2d = 0;
    int total = 0;
    Vector2d position_sum = {0.0f, 0.0f};
    for (int i = 0; i < count && next_sid <= SCENE_MAX_SID; i++)
    {
        const Body2d *entity = Universe_GetBody2d(&G_Universe, ids[i], NULL);
        if (entity && IsCopyable2d(entity) && !SceneSid_Find(&ctx, ids[i]) &&
            SceneSid_Add(&ctx, ids[i], next_sid, 0, entity))
        {
            next_sid++;
            list[count_2d++] = ids[i];
            position_sum.x += entity->anchor_position.x;
            position_sum.y += entity->anchor_position.y;
        }
    }
    total = count_2d;
    for (int i = 0; i < count && next_sid <= SCENE_MAX_SID; i++)
    {
        const Body3d *body = World3d_GetBody(ids[i], NULL);
        if (body && !SceneSid_Find(&ctx, ids[i]) && SceneSid_Add(&ctx, ids[i], next_sid, 0, NULL))
        {
            next_sid++;
            list[total++] = ids[i];
            position_sum.x += body->position.x;
            position_sum.y += body->position.y;
        }
    }
    if (total > 0)
    {
        SceneWrite_Printf(&ctx, "{\"fragment\":%d,\"anchor\":", SCENE_FRAGMENT_VERSION);
        SceneWrite_Vec2(&ctx, (Vector2d){position_sum.x / (float)total, position_sum.y / (float)total});
        SceneWrite_Printf(&ctx, ",\n\"entities\":[");
        for (int i = 0; i < count_2d; i++)
        {
            const SceneSidEntry *entry = SceneSid_Find(&ctx, list[i]);
            SceneWrite_Printf(&ctx, i == 0 ? "\n" : ",\n");
            SceneBody2dCodec_Write(&ctx, entry->entity, entry->sid, 0);
        }
        SceneWrite_Printf(&ctx, "\n],\n\"bodies\":[");
        for (int i = count_2d; i < total; i++)
        {
            SceneWrite_Printf(&ctx, i == count_2d ? "\n" : ",\n");
            SceneBody3dCodec_WriteBody(&ctx, World3d_GetBody(list[i], NULL), SceneSid_Of(&ctx, list[i]));
        }
        SceneWrite_Printf(&ctx, "\n]}\n");
    }
    int copied = 0;
    if (total > 0 && !ctx.failed && ctx.buffer)
    {
        Clipboard_SetText(ctx.buffer);
        copied = total;
    }
    Deallocate((void **)&ctx.buffer, ctx.capacity);
    Deallocate((void **)&ctx.sid_table, table_bytes);
    Deallocate((void **)&list, sizeof(EntityId) * (size_t)count);
    return copied;
}
//----------------------------------------------------------------------------------
// Paste
//----------------------------------------------------------------------------------
// Allocate a live id for every record of `records` whose sid is valid and not yet taken, and mark it in
// ctx->kind_of_sid (which also stops a repeated sid being built twice). Records are not parsed here.
static void AllocateRecordIds(SceneLoadCtx *ctx, const cJSON *records)
{
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, records)
    {
        int sid = 0;
        if (!cJSON_IsObject(entry) || !SceneJson_Int(entry, "sid", &sid, 0, 1, SCENE_MAX_SID) || sid == 0 ||
            ctx->kind_of_sid[sid] != SCENE_SID_UNUSED)
        {
            continue;
        }
        const EntityId id = EntityRegistry_AllocateId();
        if (id != INVALID_ENTITY_ID)
        {
            ctx->new_id_of_sid[sid] = id;
            ctx->kind_of_sid[sid] = SCENE_SID_ENTITY;
        }
    }
}
// Take the pre-allocated id of a record's sid, once: later records with the same sid get INVALID_ENTITY_ID.
static EntityId TakeRecordId(SceneLoadCtx *ctx, const cJSON *entry)
{
    int sid = 0;
    if (!cJSON_IsObject(entry) || !SceneJson_Int(entry, "sid", &sid, 0, 1, SCENE_MAX_SID) || sid == 0 ||
        ctx->kind_of_sid[sid] != SCENE_SID_ENTITY)
    {
        return INVALID_ENTITY_ID;
    }
    ctx->kind_of_sid[sid] = SCENE_SID_UNUSED; // Taken
    return ctx->new_id_of_sid[sid];
}
// Remember a pasted body's id for the caller (bounded by `capacity`).
static void NotePasted(EntityId id, EntityId *out_ids, int capacity, int *pasted)
{
    if (out_ids && *pasted < capacity)
    {
        out_ids[*pasted] = id;
    }
    (*pasted)++;
}
// Build every 2D entity record into `world`, moved by `shift`. A copy starts awake and at rest, so the record's sleep
// state and motion are cleared here (the codec would otherwise restore a sleeper that nothing around it could wake).
static void PasteEntities(SceneLoadCtx *ctx, World2d *world, const cJSON *records, Vector2d shift, EntityId *out_ids,
                          int capacity, int *pasted)
{
    SceneEntityRecord *record = (SceneEntityRecord *)TryAllocateBytes(sizeof(SceneEntityRecord));
    if (!record)
    {
        return;
    }
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, records)
    {
        const EntityId id = TakeRecordId(ctx, entry);
        if (id == INVALID_ENTITY_ID)
        {
            continue;
        }
        if (!SceneBody2dCodec_Parse(ctx, entry, record))
        {
            EntityRegistry_ReleaseId(id);
            ctx->new_id_of_sid[record->sid] = INVALID_ENTITY_ID;
            continue;
        }
        record->position.x += shift.x;
        record->position.y += shift.y;
        record->velocity = (Vector2d){0.0f, 0.0f};
        record->angular_velocity = 0.0f;
        record->vz = 0.0f;
        record->sleeping = false;
        record->woken = false;
        record->sleep_timer = 0.0f;
        // A parent that was copied too (and built) keeps its child; any other parent falls back to the world, as a load does.
        EntityId parent_id = SceneLoad_IdOfSid(ctx, record->parent_sid);
        if (parent_id == INVALID_ENTITY_ID || record->parent_sid == record->sid)
        {
            parent_id = world->base.grid_space.object.id;
        }
        if (SceneBody2dCodec_Build(ctx, world, parent_id, id, record))
        {
            NotePasted(id, out_ids, capacity, pasted);
        }
        else
        {
            ctx->new_id_of_sid[record->sid] = INVALID_ENTITY_ID; // Build released the id
        }
    }
    Deallocate((void **)&record, sizeof(SceneEntityRecord));
}
// Build every 3D body record into `world`, moved by `shift` along the floor (a body keeps its height).
static void PasteBodies(SceneLoadCtx *ctx, World3d *world, const cJSON *records, Vector2d shift, EntityId *out_ids,
                        int capacity, int *pasted)
{
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, records)
    {
        const EntityId id = TakeRecordId(ctx, entry);
        if (id != INVALID_ENTITY_ID && SceneBody3dCodec_BuildCopy(ctx, world, entry, id, (Vector3d){shift.x, shift.y, 0.0f}))
        {
            NotePasted(id, out_ids, capacity, pasted);
        }
    }
}
int SceneFragment_PasteFromClipboard(World *world, Vector2d anchor, EntityId *out_ids, int capacity)
{
    const char *text = Clipboard_PeekText();
    if (!world || !text || text[0] != '{') // Ordinary clipboard text is not a fragment: cheap early exit
    {
        return 0;
    }
    cJSON *root = cJSON_Parse(text);
    int version = 0;
    Vector2d source_anchor = {0.0f, 0.0f};
    if (!root || !SceneJson_Int(root, "fragment", &version, 0, 0, 1000) || version != SCENE_FRAGMENT_VERSION ||
        !SceneJson_Vec2(root, "anchor", &source_anchor, source_anchor))
    {
        cJSON_Delete(root);
        return 0;
    }
    const size_t id_bytes = sizeof(EntityId) * ((size_t)SCENE_MAX_SID + 1u);
    const size_t kind_bytes = (size_t)SCENE_MAX_SID + 1u;
    SceneLoadCtx ctx = {0};
    ctx.new_id_of_sid = (EntityId *)TryAllocateBytes(id_bytes);
    ctx.kind_of_sid = (unsigned char *)TryAllocateBytes(kind_bytes);
    int pasted = 0;
    if (ctx.new_id_of_sid && ctx.kind_of_sid)
    {
        World2d *world_2d = World_As2d(world); // NULL for a 3D world, which takes no 2D entities
        World3d *world_3d = World_As3d(world);
        const cJSON *entities = world_2d ? SceneJson_Item(root, "entities") : NULL;
        const cJSON *bodies = world_3d ? SceneJson_Item(root, "bodies") : NULL;
        const Vector2d shift = VectorDiff_2d(anchor, source_anchor);
        // All ids first (as the loader does), so references between pasted bodies resolve in either order.
        AllocateRecordIds(&ctx, entities);
        AllocateRecordIds(&ctx, bodies);
        if (world_2d)
        {
            PasteEntities(&ctx, world_2d, entities, shift, out_ids, capacity, &pasted);
        }
        if (world_3d)
        {
            PasteBodies(&ctx, world_3d, bodies, shift, out_ids, capacity, &pasted);
        }
        if (ctx.warnings > 0)
        {
            LOG_WARN("Paste: %d problem(s) while placing the copied bodies\n", ctx.warnings);
        }
    }
    Deallocate((void **)&ctx.new_id_of_sid, id_bytes);
    Deallocate((void **)&ctx.kind_of_sid, kind_bytes);
    cJSON_Delete(root);
    return pasted;
}
