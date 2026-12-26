/**********************************************************************************************
*
COLLIDER 2D FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/collider2d_fields.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "common/common.h"                  // PI (the turn is shown in degrees)
#include "editor/undo.h"                    // Undo_NoteEdit (an accepted edit is an undo step)
#include "entities/entity_registry.h"       // EntityRegistry_GetMatter (a matter entity's pieces are derived)
#include "physics/collider2d.h"
#include "system/ui/panel_shared.h"         // PanelShared_PrimaryOfKind
#include "system/ui/state_manager_system.h" // StateManager_IsColliderViewActive (piece editing with the mouse)
#include "ui/ui.h"                          // UI_NO_VALUE_TEXT
#include "world/target_resolver.h"          // TargetRef
#include "world/universe.h"                 // G_Universe, Universe_GetEntityByID, Universe_GetWorldById
#include "world/world_internal.h"           // RemapEntityInASpace

// Degrees per radian, for the ROTATION field.
#define COLLIDER2D_DEGREES_PER_RADIAN (180.0f / PI)
// A new piece's half side, as a fraction of the collider's smaller extent.
#define COLLIDER2D_NEW_PIECE_FRACTION 0.2f

// The fields of the card, as binding keys.
typedef enum Collider2dField
{
    COLLIDER2D_FIELD_PIECE = 0, // Which piece is chosen, and its shape ("Piece 2 of 3: box")
    COLLIDER2D_FIELD_PIECE_SIZE,   // The chosen piece's full size along its own axes
    COLLIDER2D_FIELD_PIECE_OFFSET, // Its centre in the entity's axes, from the anchor
    COLLIDER2D_FIELD_PIECE_ROTATION // Its rotation relative to the entity, in degrees
} Collider2dField;

// The chosen piece of the selected entity (the COLLIDER tab's piece chips). Clamped to the entity's pieces wherever it is
// read.
static int s_selected_piece = 0;
static char s_piece_text[48]; // "Piece 2 of 8: polygon"

Newtonoid2d *Collider2dFields_SelectedEntity(void)
{
    TargetRef ref;
    return PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ? Universe_GetEntityByID(&G_Universe, ref.as.entity, NULL)
                                                               : NULL;
}

int Collider2dFields_SelectedPiece(const Newtonoid2d *entity)
{
    if (!entity || entity->collider.piece_count <= 0)
    {
        return 0;
    }
    const int count = entity->collider.piece_count;
    return (s_selected_piece < count) ? (s_selected_piece < 0 ? 0 : s_selected_piece) : count - 1;
}

void Collider2dFields_SelectPiece(int index)
{
    s_selected_piece = (index < 0) ? 0 : (index >= MAX_COLLIDER_PIECES ? MAX_COLLIDER_PIECES - 1 : index);
}

int Collider2dFields_ActivePiece(const Newtonoid2d *entity)
{
    // Not for a matter entity, whose pieces come from its cells (as a 3D matter body's: Body3dFields_ActivePiece).
    if (!entity || entity->collider.piece_count <= 0 || entity != Collider2dFields_SelectedEntity() ||
        !StateManager_IsColliderViewActive() || EntityRegistry_GetMatter(entity->id))
    {
        return -1;
    }
    return Collider2dFields_SelectedPiece(entity);
}

bool Collider2dFields_PieceWorldPose(const Newtonoid2d *entity, int piece, Vector2d *out_centre, float *out_angle)
{
    if (!entity || piece < 0 || piece >= entity->collider.piece_count)
    {
        return false;
    }
    const Piece2d *source = &entity->collider.pieces[piece];
    // The entity's own axes carry the offset into the world (as Collider2d_WorldPiece does for the corners).
    const Vector2d along_x = VectorScale_2d(entity->local_axis_x, source->offset.x);
    const Vector2d along_y = VectorScale_2d(entity->local_axis_y, source->offset.y);
    *out_centre = VectorSum_2d(entity->anchor_position, VectorSum_2d(along_x, along_y));
    *out_angle = entity->rotation + source->angle;
    return true;
}

Vector2d Collider2dFields_PieceSize(const Newtonoid2d *entity, int piece)
{
    if (!entity || piece < 0 || piece >= entity->collider.piece_count)
    {
        return ZERO_VECTOR_2D;
    }
    return VectorScale_2d(entity->collider.pieces[piece].half_extents, 2.0f);
}

Vector2d Collider2dFields_EntityLocalPoint(const Newtonoid2d *entity, Vector2d world_point)
{
    // The entity's axes are a pure turn (unit length, square), so a dot product with each gives the local coordinate.
    const Vector2d from_anchor = VectorDiff_2d(world_point, entity->anchor_position);
    return (Vector2d){(from_anchor.x * entity->local_axis_x.x) + (from_anchor.y * entity->local_axis_x.y),
                      (from_anchor.x * entity->local_axis_y.x) + (from_anchor.y * entity->local_axis_y.y)};
}

// ---- Applying an edit ----------------------------------------------------------------------------------------------

// Make `edited` the entity's collider: one undo step (the scene is still as it was), then the entity's cached geometry
// (bounds, inertia) is rebuilt from it, it is moved in its world's space map and woken. `hold_still` also stops its
// motion (the in-world drags hold an entity still while it is reshaped, as the outline editor does). False when the
// entity is not in a world.
static bool CommitCollider(Newtonoid2d *entity, const Collider2d *edited, bool hold_still)
{
    // A matter entity's pieces are derived from its cells (world/matter_entity.h): they are not edited by hand.
    if (entity && EntityRegistry_GetMatter(entity->id))
    {
        return false;
    }
    EntityId world_id = INVALID_ENTITY_ID;
    if (!entity || !Universe_GetEntityByID(&G_Universe, entity->id, &world_id))
    {
        return false;
    }
    World2d *world = Universe_GetWorldById(&G_Universe, world_id);
    if (!world)
    {
        return false;
    }
    const Matrix2x2 previous_box = Newtonoid_SnappedWorldExtent(entity); // Taken before the bounds change
    Undo_NoteEdit();
    entity->collider = *edited;
    RebuildNewtonoidGeometry(entity);
    RemapEntityInASpace(&world->grid_space.space, entity, previous_box, &world->cell_occupancy);
    WakeUp(entity);
    if (hold_still)
    {
        entity->velocity = ZERO_VECTOR_2D;
        entity->acceleration = ZERO_VECTOR_2D;
        entity->momentum = ZERO_VECTOR_2D;
        entity->angular_velocity = 0.0f;
    }
    return true;
}

// ---- Bound fields --------------------------------------------------------------------------------------------------

// DYNAMIC read of a field of the selected entity's chosen piece. With nothing selected the card keeps its place with
// the "-" placeholder (a string, not BIND_NONE, which would leave the last selection's value on show).
static BindingValue Collider2dFields_Query(int key)
{
    const Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity && PanelShared_CountKind(TARGET_KIND_ENTITY) == 0)
    {
        return (BindingValue){.type = BIND_STRING, .as.s = UI_NO_VALUE_TEXT};
    }
    if (!entity || entity->collider.piece_count <= 0)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    const int index = Collider2dFields_SelectedPiece(entity);
    const Piece2d *piece = &entity->collider.pieces[index];
    switch ((Collider2dField)key)
    {
    case COLLIDER2D_FIELD_PIECE:
    {
        static const char *const names[PIECE2D_SHAPE_COUNT] = {"box", "circle", "polygon"};
        snprintf(s_piece_text, sizeof s_piece_text, "Piece %d of %d: %s", index + 1, entity->collider.piece_count,
                 names[piece->shape]);
        return (BindingValue){.type = BIND_STRING, .as.s = s_piece_text};
    }
    case COLLIDER2D_FIELD_PIECE_SIZE:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = Collider2dFields_PieceSize(entity, index)};
    case COLLIDER2D_FIELD_PIECE_OFFSET:
        return (BindingValue){.type = BIND_VECTOR2D, .as.v = piece->offset};
    case COLLIDER2D_FIELD_PIECE_ROTATION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = piece->angle * COLLIDER2D_DEGREES_PER_RADIAN};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// The "Piece 2 of 3: box" line (or the "-" placeholder with nothing selected) for the shared COLLIDER card's Chosen row,
// which the Entity Manager binds as "sm.collider.piece" and fills from here or Body3dFields_Query by the selected kind.
BindingValue Collider2dFields_QueryPiece(void)
{
    return Collider2dFields_Query(COLLIDER2D_FIELD_PIECE);
}

// Apply an edit to the chosen piece of the selected entity; false (the field reverts) for a wrong type, an invalid
// value or no entity.
static bool Collider2dFields_Write(int key, BindingValue value)
{
    Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity || entity->collider.piece_count <= 0)
    {
        return false;
    }
    const int index = Collider2dFields_SelectedPiece(entity);
    const Piece2d *piece = &entity->collider.pieces[index];
    Vector2d offset = piece->offset;
    float angle = piece->angle;
    Vector2d half = piece->half_extents; // BOX / CIRCLE half-extents, a POLYGON's reach
    switch ((Collider2dField)key)
    {
    case COLLIDER2D_FIELD_PIECE_SIZE:
        // The full size in, half-extents out; both must be positive.
        if (value.type != BIND_VECTOR2D || !(value.as.v.x > 0.0f) || !(value.as.v.y > 0.0f))
        {
            return false;
        }
        half = VectorScale_2d(value.as.v, 0.5f);
        break;
    case COLLIDER2D_FIELD_PIECE_OFFSET:
        if (value.type != BIND_VECTOR2D)
        {
            return false;
        }
        offset = value.as.v;
        break;
    case COLLIDER2D_FIELD_PIECE_ROTATION:
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        angle = value.as.f / COLLIDER2D_DEGREES_PER_RADIAN;
        break;
    default:
        return false; // Read-only
    }
    Collider2d edited = entity->collider;
    return Collider2d_Place(&edited, index, offset, angle, half) && CommitCollider(entity, &edited, false);
}

UIBinding Collider2dFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        Collider2dField key;
        BindingValueType type;
        bool writable;
    } bindings[] = {
        {"sm.piece2d.piece_size", COLLIDER2D_FIELD_PIECE_SIZE, BIND_VECTOR2D, true},
        {"sm.piece2d.piece_offset", COLLIDER2D_FIELD_PIECE_OFFSET, BIND_VECTOR2D, true},
        {"sm.piece2d.piece_rotation", COLLIDER2D_FIELD_PIECE_ROTATION, BIND_FLOAT, true},
    };
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Collider2dFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? Collider2dFields_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

// ---- Piece edits ---------------------------------------------------------------------------------------------------

bool Collider2dFields_PlacePiece(Newtonoid2d *entity, int piece, Vector2d centre, float world_angle, Vector2d size)
{
    if (!entity || piece < 0 || piece >= entity->collider.piece_count || !(size.x > 0.0f) || !(size.y > 0.0f))
    {
        return false;
    }
    // From the world back to the entity's own axes: the centre as an offset from the anchor, the turn relative to the
    // entity's own.
    Collider2d edited = entity->collider;
    return Collider2d_Place(&edited, piece, Collider2dFields_EntityLocalPoint(entity, centre),
                            world_angle - entity->rotation, VectorScale_2d(size, 0.5f)) &&
           CommitCollider(entity, &edited, true);
}

bool Collider2dFields_SetPieceShape(Piece2dShape shape)
{
    Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity)
    {
        return false;
    }
    Collider2d edited = entity->collider;
    return Collider2d_SetShape(&edited, Collider2dFields_SelectedPiece(entity), shape) &&
           CommitCollider(entity, &edited, false);
}

bool Collider2dFields_AddPiece(void)
{
    Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity || entity->collider.piece_count >= MAX_COLLIDER_PIECES)
    {
        return false;
    }
    // A small box just beyond the collider's +x side, so it is plain to see; then it is the chosen piece.
    const Collider2d *collider = &entity->collider;
    const Vector2d extent = VectorDiff_2d(collider->bounds_max, collider->bounds_min);
    const float half = fmaxf(COLLIDER2D_NEW_PIECE_FRACTION * fminf(extent.x, extent.y), 2.0f * COLLIDER2D_MIN_SIZE);
    const Vector2d offset = {collider->bounds_max.x + half, 0.5f * (collider->bounds_min.y + collider->bounds_max.y)};
    Collider2d edited = *collider;
    if (!Collider2d_Add(&edited, PIECE2D_BOX, offset, 0.0f, (Vector2d){half, half}) ||
        !CommitCollider(entity, &edited, false))
    {
        return false;
    }
    Collider2dFields_SelectPiece(entity->collider.piece_count - 1);
    return true;
}

bool Collider2dFields_RemovePiece(void)
{
    Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity || entity->collider.piece_count <= 1)
    {
        return false; // An entity keeps at least one piece
    }
    const int index = Collider2dFields_SelectedPiece(entity);
    Collider2d edited = entity->collider;
    if (!Collider2d_Remove(&edited, index) || !CommitCollider(entity, &edited, false))
    {
        return false;
    }
    Collider2dFields_SelectPiece(index > 0 ? index - 1 : 0);
    return true;
}

bool Collider2dFields_FitToOutline(void)
{
    Newtonoid2d *entity = Collider2dFields_SelectedEntity();
    if (!entity || entity->surface.surface_vectors.count == 0)
    {
        return false;
    }
    Collider2d edited = entity->collider;
    Collider2d_FollowOutline(&edited, (const Vector2d *)entity->surface.surface_vectors.items,
                             (int)entity->surface.surface_vectors.count, entity->shape_type);
    if (!CommitCollider(entity, &edited, false))
    {
        return false;
    }
    Collider2dFields_SelectPiece(0);
    return true;
}

bool Collider2dFields_SetPolygonPoint(Newtonoid2d *entity, int piece, int point, Vector2d position)
{
    if (!entity)
    {
        return false;
    }
    Collider2d edited = entity->collider;
    return Collider2d_SetPolygonPoint(&edited, piece, point, position) && CommitCollider(entity, &edited, true);
}

bool Collider2dFields_InsertPolygonPoint(Newtonoid2d *entity, int piece, int after_point, Vector2d position)
{
    if (!entity)
    {
        return false;
    }
    Collider2d edited = entity->collider;
    return Collider2d_InsertPolygonPoint(&edited, piece, after_point, position) &&
           CommitCollider(entity, &edited, true);
}

bool Collider2dFields_RemovePolygonPoint(Newtonoid2d *entity, int piece, int point)
{
    if (!entity)
    {
        return false;
    }
    Collider2d edited = entity->collider;
    return Collider2d_RemovePolygonPoint(&edited, piece, point) && CommitCollider(entity, &edited, true);
}

// Shift a custom collider's pieces by `delta` (entity axes) without any bookkeeping; the caller rebuilds the geometry.
void Collider2dFields_KeepPiecesInPlace(Newtonoid2d *entity, Vector2d delta)
{
    if (entity && entity->collider.custom)
    {
        Collider2d_Translate(&entity->collider, delta);
    }
}
