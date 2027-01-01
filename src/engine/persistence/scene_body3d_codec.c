/**********************************************************************************************
*
SCENE BODY 3D CODEC
*
The bodies of a 3D world (world/world3d.h) in a scene file: a "bodies" array beside the world's "entities", one
object per line, in body order:
  {"sid":12,"shape":"box","half":[x,y,z],"hull":[[x,y],...],"pos":[x,y,z],"rot":[x,y,z,w],"vel":[x,y,z],
   "spin":[x,y,z],"mass":1,"restitution":0.3,"friction":0.5,"sensor":true,"sleeping":true,"sleep_timer":0.3,
   "fill":[r,g,b,a],"line":[r,g,b,a],"emissive":1,"components":{...}}  ("emissive" only when above 0)
  - "shape" is "sphere" (half [r, r, r]), "box" (half extents) or "hull" (half [x, y] the footprint's reach, which is
    worked out again on load, and z half the height; "hull" lists the footprint, centred on its centroid);
  - a compound body (body3d.h: more than one piece, or one off its centre or turned) also writes
    "pieces":[{"shape","half","hull","points","offset":[x,y,z],"rot":[x,y,z,w],"segment":n},...] ("points": a "convex"
    piece's corners, [[x,y,z],...]; "segment": the render mesh segment it follows, written only when it follows one; a
    body whose first piece is convex, or follows a segment, always has the list), its pieces with their rest offsets from the
    centre of mass and their turns in the body; a reader takes it over the single shape keys, which then describe the
    first piece (so an older reader still loads a body, as its first piece);
  - "mass" 0 is a static body; "sensor" and "sleeping" are written only when true ("sleeping" is the 2D body key too; files up to schema 3 called
    it "asleep", renamed on load by scene_migrations.c);
  - a body with MATTER (a "matter" component, entities/matter.h) lists the matter as a piece of its collider: its "pieces"
    holds one {"shape":"matter"} entry (no data: the cells are the component's) beside any pieces of its own, each written
    as above plus "material":n (the palette material, 1 .. , whose density it has; written only when not 1). The cells are
    the single source of truth for the rest, so the record has no "shape", "half" or "hull" and no "mass" (the derived hull,
    the collider's mass and the centre of mass are worked out again on load, MatterBody3d_Rebuild), except that "mass":0 is
    written for a static one (a matter body's mass is otherwise the weight of its cells and pieces). The matter entry and
    the "matter" component go together: a record has both or neither;
  - "components" is the component codec's object (scene_component_codec.c), so a body's components and its
    references to other saved ids (a projectile's owner) load as an entity's do.
Bodies take saved ids after the entities of their world (SceneIO_AssignSids), so they share one id space. The rest of
a body's state (contacts, warm starts, touches) is rebuilt by the first step after loading.
*
**********************************************************************************************/
#include "persistence/scene_internal.h"

#include <math.h>
#include <string.h>
#include "common/log.h"
#include "memory/cmemory.h"
#include "filesystem/filesystem.h" // FS_WriteFileText (saving a body prefab)
#include "persistence/scene_body_prefab.h" // The body prefab functions defined at the end of this file
#include "world/world.h"
#include "world/world3d.h"
#include "world/matter_body3d.h" // MatterBody3d_Rebuild: a matter body's collider and mass are derived on load
#include "entities/entity_registry.h"
#include "entities/prefab_json.h" // Flag names (EntityRoleFlags_ToNames and the rest), as the entity codec writes them

// The scene name of each body shape (Body3dShape order).
static const char *const s_shape_names[BODY3D_SHAPE_COUNT] = {"sphere", "box", "hull", "convex"};

// One parsed body: plain data only, so parsing can be repeated for validation without side effects.
typedef struct SceneBody3dRecord
{
    int sid;
    Body3dParams params;
    Quaternion3d orientation; // As saved (the body's own, already unit), restored exactly after Body3d_Make
    bool asleep;
    float sleep_timer;
    bool has_matter_piece; // Its pieces list has the matter entry (a placeholder hull stands in until MatterBody3d_Rebuild)
    SceneComponentSet components;
} SceneBody3dRecord;

//----------------------------------------------------------------------------------
// Writing
//----------------------------------------------------------------------------------


// A piece's shape keys: "shape", "half" and, for a hull, "hull" (its footprint), each after a comma unless `first`.
static void WriteShape(SceneWriteCtx *ctx, const Body3dPiece *piece, bool first)
{
    SceneWrite_Printf(ctx, "%s\"shape\":\"%s\",\"half\":", first ? "" : ",", s_shape_names[piece->shape]);
    SceneWrite_Vec3(ctx, piece->half_extents);
    if (piece->shape == BODY3D_SHAPE_HULL)
    {
        SceneWrite_Printf(ctx, ",\"hull\":[");
        for (int i = 0; i < piece->hull_count; i++)
        {
            SceneWrite_Printf(ctx, i == 0 ? "" : ",");
            SceneWrite_Vec2(ctx, piece->hull_points[i]);
        }
        SceneWrite_Printf(ctx, "]");
    }
    if (piece->shape == BODY3D_SHAPE_CONVEX)
    {
        // Its corners (its faces and edges are worked out again from them on load).
        SceneWrite_Printf(ctx, ",\"points\":[");
        const Body3dConvex *convex = Body3dConvex_Get(piece->convex);
        for (int i = 0; convex && i < convex->point_count; i++)
        {
            SceneWrite_Printf(ctx, i == 0 ? "" : ",");
            SceneWrite_Vec3(ctx, convex->points[i]);
        }
        SceneWrite_Printf(ctx, "]");
    }
}

// [x,y,z,w].
static void WriteQuaternion(SceneWriteCtx *ctx, Quaternion3d q)
{
    SceneWrite_Printf(ctx, "[");
    SceneWrite_Float(ctx, q.x);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, q.y);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, q.z);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, q.w);
    SceneWrite_Printf(ctx, "]");
}

// Whether the body is the single shape of before: one sphere, box or hull at its centre, in its own axes (then no
// "pieces"; a convex piece always goes in "pieces", which is the only place it can be read from).
static bool IsSingleShape(const Body3d *body)
{
    const Body3dPiece *piece = &body->pieces[0];
    // A piece that follows a mesh segment also needs the list (its "segment" key lives there).
    return body->piece_count == 1 && piece->shape != BODY3D_SHAPE_CONVEX && !piece->follows_segment &&
           piece->offset.x == 0.0f && piece->offset.y == 0.0f && piece->offset.z == 0.0f &&
           piece->orientation.x == 0.0f && piece->orientation.y == 0.0f && piece->orientation.z == 0.0f;
}

// One body as a single JSON object.
void SceneBody3dCodec_WriteBody(SceneWriteCtx *ctx, const Body3d *body, int sid)
{
    // The first piece's shape keys always (so a file reads as before for a single shape), then the full list of
    // pieces with their offsets and turns when there is more than that (a reader takes "pieces" over the shape keys).
    SceneWrite_Printf(ctx, "{\"sid\":%d", sid);
    // A body with matter lists it as a piece (its cells are saved as its "matter" component) and saves no shape keys: the
    // derived hull is worked out again on load, so only the matter entry and the body's own pieces are written.
    const bool matter = Matter_IsMatter(body->id);
    if (!matter)
    {
        SceneWrite_Printf(ctx, ",");
        WriteShape(ctx, &body->pieces[0], true);
    }
    if (matter || !IsSingleShape(body))
    {
        SceneWrite_Printf(ctx, ",\"pieces\":[");
        bool first_entry = true;
        if (matter)
        {
            SceneWrite_Printf(ctx, "{\"shape\":\"matter\"}");
            first_entry = false;
        }
        for (int i = 0; i < body->piece_count; i++)
        {
            if (matter && body->pieces[i].role == PIECE_ROLE_MATTER_HULL)
            {
                continue; // Derived from the cells
            }
            SceneWrite_Printf(ctx, first_entry ? "{" : ",{");
            first_entry = false;
            WriteShape(ctx, &body->pieces[i], true);
            SceneWrite_Printf(ctx, ",\"offset\":");
            SceneWrite_Vec3(ctx, body->pieces[i].offset);
            SceneWrite_Printf(ctx, ",\"rot\":");
            WriteQuaternion(ctx, body->pieces[i].orientation);
            if (body->pieces[i].follows_segment)
            {
                SceneWrite_Printf(ctx, ",\"segment\":%d", body->pieces[i].segment); // The mesh segment it follows
            }
            if (matter && body->pieces[i].material > 1)
            {
                SceneWrite_Printf(ctx, ",\"material\":%d", body->pieces[i].material); // The palette material it weighs as
            }
            SceneWrite_Printf(ctx, "}");
        }
        SceneWrite_Printf(ctx, "]");
    }
    SceneWrite_Printf(ctx, ",\"pos\":");
    SceneWrite_Vec3(ctx, body->position);
    SceneWrite_Printf(ctx, ",\"rot\":[");
    SceneWrite_Float(ctx, body->orientation.x);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, body->orientation.y);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, body->orientation.z);
    SceneWrite_Printf(ctx, ",");
    SceneWrite_Float(ctx, body->orientation.w);
    SceneWrite_Printf(ctx, "],\"vel\":");
    SceneWrite_Vec3(ctx, body->linear_velocity);
    SceneWrite_Printf(ctx, ",\"spin\":");
    SceneWrite_Vec3(ctx, body->angular_velocity);
    // A matter body's mass is derived from its cells; only "static" (0) is saved, since a missing mass loads as dynamic.
    if (!matter || body->mass == 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"mass\":");
        SceneWrite_Float(ctx, body->mass);
    }
    SceneWrite_Printf(ctx, ",\"restitution\":");
    SceneWrite_Float(ctx, body->restitution);
    SceneWrite_Printf(ctx, ",\"friction\":");
    SceneWrite_Float(ctx, body->friction);
    // Its flags as a 2D body's are written (SceneBody2dCodec_Write): the same keys and lower-case names, so a sensor
    // is its SENSOR capability (the older "sensor" key is still read).
    const char *names[16];
    size_t count = EntityRoleFlags_ToNames(body->flags.roles, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"roles\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityRoleFlags_ToNames(body->flags.collision_role_mask, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"collides_with\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityCapabilityFlags_ToNames(body->flags.capabilities, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"capabilities\":");
    SceneWrite_NameArray(ctx, names, count);
    count = EntityConstraintFlags_ToNames(body->flags.constraints, names, sizeof names / sizeof names[0]);
    SceneWrite_Printf(ctx, ",\"constraints\":");
    SceneWrite_NameArray(ctx, names, count);
    SceneWrite_Printf(ctx, ",\"visible\":%s,\"selectable\":%s",
                      (body->flags.status_flags & ENTITY_STATUS_FLAG_VISIBLE) ? "true" : "false",
                      (body->flags.status_flags & ENTITY_STATUS_FLAG_SELECTABLE) ? "true" : "false");
    if (body->asleep)
    {
        SceneWrite_Printf(ctx, ",\"sleeping\":true");
    }
    SceneWrite_Printf(ctx, ",\"sleep_timer\":");
    SceneWrite_Float(ctx, body->sleep_timer);
    SceneWrite_Printf(ctx, ",\"fill\":");
    SceneWrite_Colour(ctx, body->fill_colour);
    SceneWrite_Printf(ctx, ",\"line\":");
    SceneWrite_Colour(ctx, body->line_colour);
    if (body->emissive > 0.0f)
    {
        SceneWrite_Printf(ctx, ",\"emissive\":");
        SceneWrite_Float(ctx, body->emissive);
    }
    // Written only when not the default, as the entity codec does, so ordinary scenes are unchanged.
    if (body->gravity_scale != 1.0f)
    {
        SceneWrite_Printf(ctx, ",\"gravity_scale\":");
        SceneWrite_Float(ctx, body->gravity_scale);
    }
    if (body->line_width != OUTLINE_DEFAULT_LINE_WIDTH)
    {
        SceneWrite_Printf(ctx, ",\"line_width\":");
        SceneWrite_Float(ctx, body->line_width);
    }
    SceneComponentCodec_Write(ctx, body->id);
    SceneWrite_Printf(ctx, "}");
}

void SceneBody3dCodec_Write(SceneWriteCtx *ctx, World3d *world)
{
    if (!world)
    {
        return;
    }
    const World3d *w = world;
    SceneWrite_Printf(ctx, ",\n\"bodies\":[");
    bool first = true;
    for (int i = 0; i < World3d_BodyCount(w) && !ctx->failed; i++)
    {
        int sid = SceneSid_Of(ctx, World3d_Bodies(w)[i].id);
        if (sid == 0)
        {
            continue; // No id, or skipped by the sid pass
        }
        SceneWrite_Printf(ctx, first ? "\n" : ",\n");
        SceneBody3dCodec_WriteBody(ctx, &World3d_Bodies(w)[i], sid);
        first = false;
    }
    SceneWrite_Printf(ctx, "\n]");
}

//----------------------------------------------------------------------------------
// Loading
//----------------------------------------------------------------------------------

// Read `count` finite numbers from a JSON array of exactly that length.
static bool ReadFloats(const cJSON *array, float *out, int count)
{
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) != count)
    {
        return false;
    }
    for (int i = 0; i < count; i++)
    {
        const cJSON *item = cJSON_GetArrayItem(array, i);
        if (!cJSON_IsNumber(item) || !isfinite((float)item->valuedouble))
        {
            return false;
        }
        out[i] = (float)item->valuedouble;
    }
    return true;
}


// Read the "hull" footprint of `json` (3 .. BODY3D_MAX_HULL_POINTS corners). False (with ctx->error set) when invalid.
static bool ReadHull(SceneLoadCtx *ctx, const cJSON *json, int sid, int *out_count, Vector2d *out_points)
{
    const cJSON *hull = SceneJson_Item(json, "hull");
    int count = cJSON_IsArray(hull) ? cJSON_GetArraySize(hull) : 0;
    if (count < 3 || count > BODY3D_MAX_HULL_POINTS)
    {
        return SceneLoad_Fail(ctx, "3d body %d has an invalid hull", sid);
    }
    for (int i = 0; i < count; i++)
    {
        if (!SceneJson_ReadVec2(cJSON_GetArrayItem(hull, i), &out_points[i]))
        {
            return SceneLoad_Fail(ctx, "3d body %d has an invalid hull corner", sid);
        }
    }
    *out_count = count;
    return true;
}


// Parse one piece object of a body's "pieces": its shape keys, "offset" and "rot" (a rotation). False (with ctx->error
// set) when malformed; the sizes themselves are checked by Body3d_Make with the rest of the body.
static bool ParsePiece(SceneLoadCtx *ctx, const cJSON *json, int sid, Body3dPiece *out)
{
    *out = (Body3dPiece){.orientation = IDENTITY_QUATERNION};
    const int shape = cJSON_IsObject(json) ? SceneJson_EnumIndex(SceneJson_String(json, "shape"), s_shape_names, BODY3D_SHAPE_COUNT) : -1;
    float rot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const cJSON *rot_item = SceneJson_Item(json, "rot");
    if (shape < 0 || !SceneJson_Vec3(json, "half", &out->half_extents, ZERO_VECTOR_3D) ||
        !SceneJson_Vec3(json, "offset", &out->offset, ZERO_VECTOR_3D) || (rot_item && !ReadFloats(rot_item, rot, 4)))
    {
        return SceneLoad_Fail(ctx, "3d body %d has an invalid piece", sid);
    }
    const float length_sq = (rot[0] * rot[0]) + (rot[1] * rot[1]) + (rot[2] * rot[2]) + (rot[3] * rot[3]);
    if (fabsf(length_sq - 1.0f) > 1e-3f)
    {
        return SceneLoad_Fail(ctx, "3d body %d has a piece turned by something that is not a rotation", sid);
    }
    out->shape = (Body3dShape)shape;
    out->orientation = (Quaternion3d){rot[0], rot[1], rot[2], rot[3]};
    // The render mesh segment it follows ("segment", optional: absent follows none).
    int segment = -1;
    if (!SceneJson_Int(json, "segment", &segment, -1, 0, 1 << 20))
    {
        return SceneLoad_Fail(ctx, "3d body %d has a piece with an invalid segment", sid);
    }
    out->follows_segment = (segment >= 0);
    out->segment = out->follows_segment ? segment : 0;
    // The palette material it weighs as (only a matter body's own piece reads it; absent: material 1).
    int material = 1;
    if (!SceneJson_Int(json, "material", &material, 1, 1, MATTER_GRID_MAX_MATERIAL))
    {
        return SceneLoad_Fail(ctx, "3d body %d has a piece with an invalid material", sid);
    }
    out->material = material;
    if (out->shape == BODY3D_SHAPE_CONVEX)
    {
        // Its corners, 4 .. BODY3D_MAX_CONVEX_POINTS of them.
        const cJSON *points = SceneJson_Item(json, "points");
        const int count = cJSON_IsArray(points) ? cJSON_GetArraySize(points) : 0;
        if (count < 4 || count > BODY3D_MAX_CONVEX_POINTS)
        {
            return SceneLoad_Fail(ctx, "3d body %d has a convex piece with an invalid corner list", sid);
        }
        Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
        for (int i = 0; i < count; i++)
        {
            float v[3];
            if (!ReadFloats(cJSON_GetArrayItem(points, i), v, 3))
            {
                return SceneLoad_Fail(ctx, "3d body %d has an invalid convex corner", sid);
            }
            corners[i] = (Vector3d){v[0], v[1], v[2]};
        }
        // Its solid in the shared store (body3d.h). Adding one touches no scene state: a solid no body uses is freed by
        // the next collection, so a load that fails later leaves nothing behind.
        out->convex = Body3dConvex_FromPoints(corners, count);
        if (out->convex == BODY3D_NO_CONVEX)
        {
            return SceneLoad_Fail(ctx, "3d body %d has a convex piece whose corners make no solid", sid);
        }
        return true;
    }
    return out->shape != BODY3D_SHAPE_HULL || ReadHull(ctx, json, sid, &out->hull_count, out->hull_points);
}

// Parse one body object. No live state is touched. False (with ctx->error set) when malformed; the body is also
// checked by Body3d_Make, so anything it would refuse is refused here.
static bool ParseBody(SceneLoadCtx *ctx, const cJSON *json, SceneBody3dRecord *out)
{
    memset(out, 0, sizeof *out);
    if (!cJSON_IsObject(json) || !SceneJson_Int(json, "sid", &out->sid, 0, 1, SCENE_MAX_SID) || out->sid == 0)
    {
        return SceneLoad_Fail(ctx, "A 3d body has a missing or invalid id");
    }
    Body3dParams *p = &out->params;
    const char *shape = SceneJson_String(json, "shape");
    int shape_index = SceneJson_EnumIndex(shape, s_shape_names, BODY3D_SHAPE_COUNT);
    // A body with matter lists it as an entry of its pieces and has no shape keys (checked against its components once
    // they are parsed, below): a placeholder hull stands in for the Body3d_Make check and until MatterBody3d_Rebuild
    // derives the real one.
    const cJSON *components_json = SceneJson_Item(json, "components");
    const cJSON *pieces = SceneJson_Item(json, "pieces");
    for (int i = 0; cJSON_IsArray(pieces) && i < cJSON_GetArraySize(pieces); i++)
    {
        const char *entry_shape = SceneJson_String(cJSON_GetArrayItem(pieces, i), "shape");
        out->has_matter_piece = out->has_matter_piece || (entry_shape && !strcmp(entry_shape, "matter"));
    }
    if (shape_index < 0 && !out->has_matter_piece)
    {
        // A matter body saved before its matter was listed in its pieces has a matter component and no shape at all.
        const bool old_matter = cJSON_IsObject(components_json) && SceneJson_Item(components_json, "matter") != NULL;
        return SceneLoad_Fail(ctx, old_matter ? "3d body %d is a matter body saved before the matter was listed in its pieces"
                                              : "3d body %d has an unknown shape",
                              out->sid);
    }
    p->shape = out->has_matter_piece ? BODY3D_SHAPE_BOX : (Body3dShape)shape_index;
    p->half_extents = (Vector3d){0.5f, 0.5f, 0.5f};
    float rot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const cJSON *rot_item = SceneJson_Item(json, "rot");
    bool sensor = false;
    if (!SceneJson_Vec3(json, "half", &p->half_extents, out->has_matter_piece ? p->half_extents : ZERO_VECTOR_3D) ||
        !SceneJson_Vec3(json, "pos", &p->position, ZERO_VECTOR_3D) ||
        !SceneJson_Vec3(json, "vel", &p->linear_velocity, ZERO_VECTOR_3D) ||
        !SceneJson_Vec3(json, "spin", &p->angular_velocity, ZERO_VECTOR_3D) || (rot_item && !ReadFloats(rot_item, rot, 4)) ||
        !SceneJson_Float(json, "mass", &p->mass, 1.0f) || !SceneJson_Float(json, "restitution", &p->restitution, 0.3f) ||
        !SceneJson_Float(json, "friction", &p->friction, 0.5f) || !SceneJson_Bool(json, "sensor", &sensor, false) ||
        !SceneJson_Bool(json, "sleeping", &out->asleep, false) ||
        !SceneJson_Float(json, "sleep_timer", &out->sleep_timer, 0.0f) ||
        !SceneJson_Float(json, "emissive", &p->emissive, 0.0f) ||
        !SceneJson_Float(json, "gravity_scale", &p->gravity_scale, 1.0f) ||
        !SceneJson_Float(json, "line_width", &p->line_width, OUTLINE_DEFAULT_LINE_WIDTH) ||
        !SceneJson_Colour(json, "fill", &p->fill_colour, (ColourRgba){200, 200, 200, 255}) ||
        !SceneJson_Colour(json, "line", &p->line_colour, (ColourRgba){40, 32, 28, 255}))
    {
        return SceneLoad_Fail(ctx, "3d body %d has an invalid field", out->sid);
    }
    p->sensor = sensor; // The older key: adds the SENSOR capability
    p->has_gravity_scale = true; // Read above (absent: 1)
    p->has_line_width = true;    // Read above (absent: the default outline)
    // Its flags, as a 2D body's are read (absent: a new body's defaults, so older files load as they did).
    unsigned roles = 0, collides_with = 0, capabilities = 0, constraints = 0;
    bool visible = true, selectable = true;
    int unknown = 0;
    const Body3dFlags defaults = Body3d_DefaultFlags();
    if (!SceneJson_Flags(json, "roles", SceneFlag_Role, defaults.roles, &roles, &unknown) ||
        !SceneJson_Flags(json, "collides_with", SceneFlag_Role, defaults.collision_role_mask, &collides_with, &unknown) ||
        !SceneJson_Flags(json, "capabilities", SceneFlag_Capability, defaults.capabilities, &capabilities, &unknown) ||
        !SceneJson_Flags(json, "constraints", SceneFlag_Constraint, defaults.constraints, &constraints, &unknown) ||
        !SceneJson_Bool(json, "visible", &visible, true) || !SceneJson_Bool(json, "selectable", &selectable, true))
    {
        return SceneLoad_Fail(ctx, "3d body %d has invalid flags", out->sid);
    }
    p->has_flags = true;
    p->flags = (Body3dFlags){.roles = (EntityRoleFlags)roles,
                             .collision_role_mask = (EntityRoleFlags)collides_with,
                             .capabilities = (EntityCapabilityFlags)capabilities,
                             .constraints = (EntityConstraintFlags)constraints,
                             .status_flags = (EntityStatusFlags)(ENTITY_STATUS_FLAG_ALIVE |
                                                                 (visible ? ENTITY_STATUS_FLAG_VISIBLE : 0) |
                                                                 (selectable ? ENTITY_STATUS_FLAG_SELECTABLE : 0))};
    // The orientation must be a rotation (unit, within rounding).
    out->orientation = (Quaternion3d){rot[0], rot[1], rot[2], rot[3]};
    float length_sq = (rot[0] * rot[0]) + (rot[1] * rot[1]) + (rot[2] * rot[2]) + (rot[3] * rot[3]);
    if (fabsf(length_sq - 1.0f) > 1e-3f)
    {
        return SceneLoad_Fail(ctx, "3d body %d has an orientation that is not a rotation", out->sid);
    }
    p->orientation = out->orientation;
    if (p->shape == BODY3D_SHAPE_HULL && !ReadHull(ctx, json, out->sid, &p->hull_count, p->hull_points))
    {
        return false;
    }
    // A compound body: its pieces (taken over the single shape keys above; a convex shape is only read from them). A
    // matter entry is no piece of its own: the placeholder hull is added after the others instead.
    if (!pieces && p->shape == BODY3D_SHAPE_CONVEX)
    {
        return SceneLoad_Fail(ctx, "3d body %d is convex but has no pieces list", out->sid);
    }
    if (pieces)
    {
        const int piece_count = cJSON_IsArray(pieces) ? cJSON_GetArraySize(pieces) : 0;
        if (piece_count < 1 || piece_count > BODY3D_MAX_PIECES)
        {
            return SceneLoad_Fail(ctx, "3d body %d has an invalid pieces list", out->sid);
        }
        int own_count = 0;
        int matter_entries = 0;
        for (int i = 0; i < piece_count; i++)
        {
            const cJSON *entry = cJSON_GetArrayItem(pieces, i);
            const char *entry_shape = SceneJson_String(entry, "shape");
            if (entry_shape && !strcmp(entry_shape, "matter"))
            {
                matter_entries++;
                continue;
            }
            if (!ParsePiece(ctx, entry, out->sid, &p->pieces[own_count]))
            {
                return false;
            }
            own_count++;
        }
        if (matter_entries > 1)
        {
            return SceneLoad_Fail(ctx, "3d body %d lists its matter more than once", out->sid);
        }
        p->piece_count = own_count;
    }
    if (out->has_matter_piece)
    {
        // The placeholder hull (the rebuild writes the real one and keeps the pieces before it), and a mass centre of 0: the
        // saved offsets and the grid's origin are both measured from the centre of mass already, so nothing is to move.
        p->pieces[p->piece_count++] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX, .half_extents = {0.5f, 0.5f, 0.5f},
                                                    .orientation = IDENTITY_QUATERNION, .role = PIECE_ROLE_MATTER_HULL};
        p->has_mass_properties = true;
        p->mass_centre = ZERO_VECTOR_3D;
        p->mass_inertia = (Basis3d){{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    }
    Body3d check;
    if (!Body3d_Make(p, &check) || !(out->sleep_timer >= 0.0f))
    {
        return SceneLoad_Fail(ctx, "3d body %d is not a valid body", out->sid);
    }
    if (!SceneComponentCodec_Parse(ctx, components_json, &out->components))
    {
        return false;
    }
    // The matter entry and the matter component go together.
    const bool has_matter_component = (out->components.present & (1u << ENTITY_COMPONENT_MATTER)) != 0;
    if (out->has_matter_piece != has_matter_component)
    {
        return SceneLoad_Fail(ctx, out->has_matter_piece ? "3d body %d lists matter in its pieces but has no valid matter component"
                                                         : "3d body %d has a matter component but does not list it in its pieces (saved before the matter piece?)",
                              out->sid);
    }
    return true;
}

bool SceneBody3dCodec_Validate(SceneLoadCtx *ctx, const cJSON *world_json, int world_sid, bool is_3d)
{
    const cJSON *bodies = SceneJson_Item(world_json, "bodies");
    if (!bodies)
    {
        return true;
    }
    if (!cJSON_IsArray(bodies) || (!is_3d && cJSON_GetArraySize(bodies) > 0))
    {
        return SceneLoad_Fail(ctx, "World %d has a bodies list it cannot hold", world_sid);
    }
    SceneBody3dRecord *record = (SceneBody3dRecord *)TryAllocateBytes(sizeof(SceneBody3dRecord));
    if (!record)
    {
        return SceneLoad_Fail(ctx, "Out of memory while validating 3d bodies");
    }
    bool ok = true;
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, bodies)
    {
        if (++ctx->entity_total > SCENE_MAX_ENTITIES)
        {
            ok = SceneLoad_Fail(ctx, "The file holds more than %d entities", SCENE_MAX_ENTITIES);
            break;
        }
        if (!ParseBody(ctx, entry, record))
        {
            ok = false;
            break;
        }
        if (ctx->kind_of_sid[record->sid] != SCENE_SID_UNUSED)
        {
            ok = SceneLoad_Fail(ctx, "Saved id %d is used twice", record->sid);
            break;
        }
        ctx->kind_of_sid[record->sid] = SCENE_SID_ENTITY;
    }
    Deallocate((void **)&record, sizeof(SceneBody3dRecord));
    return ok;
}

// Make one parsed body, attach its components and add it to `world` under the pre-allocated id. With `stand_at` set
// (a prefab spawn) the body is first stood on the floor at that point: x and y from it, z so that the lowest corner of
// the body's bounds sits just above the floor. The id is released when the body could not be placed. False on failure.
static bool BuildBody(SceneLoadCtx *ctx, World3d *world, SceneBody3dRecord *record, EntityId id,
                      const Vector2d *stand_at)
{
    Body3d body;
    if (!Body3d_Make(&record->params, &body))
    {
        EntityRegistry_ReleaseId(id);
        return false;
    }
    // The saved state Body3d_Make does not take: the exact orientation and the sleep state.
    body.orientation = record->orientation;
    body.asleep = record->asleep;
    body.sleep_timer = record->sleep_timer;
    // Components first, before the body is placed, as for an entity.
    SceneComponentCodec_Attach(ctx, id, &record->components);
    // A matter body's collider and mass are derived from its cells now they are attached; the rebuild keeps the
    // orientation, but the exact saved state is put back after it as above.
    bool placed = true;
    if (Matter_IsMatter(id))
    {
        body.id = id;
        placed = MatterBody3d_Rebuild(&body);
        body.orientation = record->orientation;
        body.asleep = record->asleep;
        body.sleep_timer = record->sleep_timer;
    }
    else if (record->has_matter_piece)
    {
        placed = false; // Its matter could not be bound: the hull is a placeholder
    }
    if (placed && stand_at)
    {
        // Lowest point of the oriented bounds: rotate the 8 corners of the local box and take the smallest z. This runs
        // after the matter rebuild because that moves the centre of mass (and so the local bounds).
        Vector3d low, high;
        Body3d_LocalBounds(&body, &low, &high);
        float lowest = INFINITY;
        for (int corner = 0; corner < 8; corner++)
        {
            const Vector3d local = {(corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y,
                                    (corner & 4) ? high.z : low.z};
            const float z = Quaternion_RotateVector(body.orientation, local).z;
            lowest = z < lowest ? z : lowest;
        }
        body.position.x = stand_at->x;
        body.position.y = stand_at->y;
        body.position.z = 0.01f - lowest;
    }
    if (placed && World3d_AddBodyWithId(world, &body, id) != INVALID_ENTITY_ID)
    {
        return true;
    }
    EntityRegistry_ReleaseId(id);
    return false;
}
void SceneBody3dCodec_Build(SceneLoadCtx *ctx, World3d *world, const cJSON *world_json)
{
    const cJSON *bodies = SceneJson_Item(world_json, "bodies");
    if (!cJSON_IsArray(bodies) || !world)
    {
        return;
    }
    SceneBody3dRecord *record = (SceneBody3dRecord *)TryAllocateBytes(sizeof(SceneBody3dRecord));
    if (!record)
    {
        SceneLoad_Warn(ctx, "Out of memory building the 3d bodies of a world: they were dropped");
        return;
    }
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, bodies)
    {
        if (!ParseBody(ctx, entry, record))
        {
            continue; // Validated in phase A, so this is not expected
        }
        // A saved sleeper counts in the load's sleep figures as a 2D one does (the "saved" and "sleeping" numbers of
        // the load line and the sleeper audit, scene_io.c).
        if (record->asleep)
        {
            ctx->sleeping_in_file++;
        }
        if (BuildBody(ctx, world, record, SceneLoad_IdOfSid(ctx, record->sid), NULL))
        {
            ctx->entity_loaded++;
            ctx->sleeping_loaded += record->asleep ? 1 : 0;
        }
        else
        {
            ctx->entity_failed++;
            ctx->new_id_of_sid[record->sid] = INVALID_ENTITY_ID;
            SceneLoad_Warn(ctx, "3d body %d could not be placed in its world and was dropped", record->sid);
        }
    }
    Deallocate((void **)&record, sizeof(SceneBody3dRecord));
}
// A copy is a new body, so it starts awake and at rest (a sleeper would not be woken by its new neighbours, and a moving
// source would fly off) and is moved by `shift`; everything else is the record as written.
bool SceneBody3dCodec_BuildCopy(SceneLoadCtx *ctx, World3d *world, const cJSON *json, EntityId id, Vector3d shift)
{
    SceneBody3dRecord *record = (SceneBody3dRecord *)TryAllocateBytes(sizeof(SceneBody3dRecord));
    if (!record || !world || id == INVALID_ENTITY_ID)
    {
        Deallocate((void **)&record, sizeof(SceneBody3dRecord));
        EntityRegistry_ReleaseId(id);
        return false;
    }
    bool built = false;
    if (ParseBody(ctx, json, record))
    {
        record->params.position = VectorSum_3d(record->params.position, shift);
        record->params.linear_velocity = ZERO_VECTOR_3D;
        record->params.angular_velocity = ZERO_VECTOR_3D;
        record->asleep = false;
        record->sleep_timer = 0.0f;
        built = BuildBody(ctx, world, record, id, NULL); // Releases the id itself when it fails
    }
    else
    {
        EntityRegistry_ReleaseId(id);
    }
    Deallocate((void **)&record, sizeof(SceneBody3dRecord));
    return built;
}
//----------------------------------------------------------------------------------
// Prefabs
//----------------------------------------------------------------------------------
bool SceneBodyPrefab_Validate(const cJSON *body)
{
    SceneLoadCtx ctx = {.quiet = true};
    SceneBody3dRecord *record = (SceneBody3dRecord *)TryAllocateBytes(sizeof(SceneBody3dRecord));
    if (!record)
    {
        return false;
    }
    const bool ok = ParseBody(&ctx, body, record);
    if (!ok)
    {
        LOG_WARN("Body prefab rejected: %s\n", ctx.error);
    }
    Deallocate((void **)&record, sizeof(SceneBody3dRecord));
    return ok;
}
EntityId SceneBodyPrefab_Spawn(World3d *world, const cJSON *body, Vector2d floor_point)
{
    if (!world)
    {
        return INVALID_ENTITY_ID;
    }
    SceneLoadCtx ctx = {0}; // No id table: a prefab holds no references to other objects
    SceneBody3dRecord *record = (SceneBody3dRecord *)TryAllocateBytes(sizeof(SceneBody3dRecord));
    if (!record)
    {
        return INVALID_ENTITY_ID;
    }
    EntityId id = INVALID_ENTITY_ID;
    if (ParseBody(&ctx, body, record))
    {
        id = EntityRegistry_AllocateId();
        if (id != INVALID_ENTITY_ID && !BuildBody(&ctx, world, record, id, &floor_point))
        {
            id = INVALID_ENTITY_ID; // BuildBody released the id
        }
    }
    Deallocate((void **)&record, sizeof(SceneBody3dRecord));
    return id;
}
// Write the body `body_id` as a body prefab file (see SceneBodyPrefab_SaveBody).
bool SceneBodyPrefab_Save(EntityId body_id, const char *prefab_id, const char *path)
{
    return SceneBodyPrefab_SaveBody(World3d_GetBody(body_id, NULL), prefab_id, path);
}
// Write `source` as a body prefab file. The document is built in memory with the scene writer (so a prefab holds exactly
// the record a scene does) and written in one go.
bool SceneBodyPrefab_SaveBody(const Body3d *source, const char *prefab_id, const char *path)
{
    if (!source || !prefab_id || !path)
    {
        return false;
    }
    // A prefab is a template: copy the body and reset its pose and motion (the spawn tool stands it on the floor).
    Body3d body = *source;
    body.position = (Vector3d){0.0f, 0.0f, 0.0f};
    body.orientation = (Quaternion3d){0.0f, 0.0f, 0.0f, 1.0f};
    body.linear_velocity = (Vector3d){0.0f, 0.0f, 0.0f};
    body.angular_velocity = (Vector3d){0.0f, 0.0f, 0.0f};
    body.asleep = false;
    body.sleep_timer = 0.0f;
    // Memory writer with no id table: a prefab holds no references to other objects (ctx.prefab skips them).
    SceneWriteCtx ctx = {0};
    ctx.to_memory = true;
    ctx.prefab = true;
    SceneWrite_Printf(&ctx, "{\"schema_version\":1,\"prefab_id\":");
    SceneWrite_String(&ctx, prefab_id);
    SceneWrite_Printf(&ctx, ",\"body\":");
    SceneBody3dCodec_WriteBody(&ctx, &body, 1); // "sid" is required by the record format and ignored on load
    SceneWrite_Printf(&ctx, "}\n");
    bool ok = !ctx.failed && ctx.buffer && FS_WriteFileText(path, ctx.buffer);
    if (ctx.buffer)
    {
        Deallocate((void **)&ctx.buffer, ctx.capacity);
    }
    return ok;
}
