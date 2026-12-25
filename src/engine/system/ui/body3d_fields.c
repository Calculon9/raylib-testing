/**********************************************************************************************
*
BODY 3D FIELDS MODULE (implementation)
*
**********************************************************************************************/
#include "system/ui/body3d_fields.h"

#include <math.h> // isfinite (the gravity scale)
#include <stdio.h>
#include <string.h>
#include "system/ui/panel_shared.h" // PanelShared_PrimaryOfKind
#include "world/target_resolver.h"  // TargetRef
#include "world/world3d.h"          // World3d_BodyOfId
#include "colour/colour.h"          // Colour_ParseText / Colour_FormatText (the LOOK colours)
#include "physics/newtonoid.h"     // NEWTONOID_MAX_EMISSIVE
#include "common/common.h"        // PI (the turns are shown in degrees)
#include "math/geometry.h"            // ConvexHull_2d (a convex piece made a prism)
#include "entities/entity_registry.h" // EntityRegistry_GetMesh (a reshaped body's mesh is kept in place)
#include "editor/undo.h"              // Undo_NoteEdit (a reshape is an undo step)
#include "system/ui/state_manager_system.h" // StateManager_IsColliderViewActive (piece editing with the mouse)

// Degrees per radian, for the TURN field.
#define BODY3D_DEGREES_PER_RADIAN (180.0f / PI)

// The fields of the card, as binding keys.
typedef enum Body3dField
{
    BODY3D_FIELD_SHAPE = 0,
    BODY3D_FIELD_SIZE,
    BODY3D_FIELD_POS,
    BODY3D_FIELD_TURN,     // The orientation as turns about x, y and z in degrees (Quaternion_ToTurns)
    BODY3D_FIELD_VEL,
    BODY3D_FIELD_SPIN,
    BODY3D_FIELD_MASS,
    BODY3D_FIELD_RESTITUTION,
    BODY3D_FIELD_FRICTION,
    BODY3D_FIELD_STATE,
    BODY3D_FIELD_FILL,     // LOOK: the fill colour as text ("#RRGGBB" or a name, Colour_ParseText)
    BODY3D_FIELD_LINE,     // LOOK: the edge colour
    BODY3D_FIELD_EMISSIVE, // LOOK: the glow, 0 .. NEWTONOID_MAX_EMISSIVE
    BODY3D_FIELD_GRAVITY_SCALE, // How strongly gravity pulls it (as a 2D entity's Grav. scale)
    BODY3D_FIELD_LINE_WIDTH,    // LOOK: its outline width in pixels, 0 .. NEWTONOID_MAX_LINE_WIDTH
    BODY3D_FIELD_PIECE,         // SHAPE tab: which piece is chosen, and its shape ("Piece 2 of 3: box")
    BODY3D_FIELD_PIECE_SIZE,    // The chosen piece's size (as the body's Size for a single shape)
    BODY3D_FIELD_PIECE_OFFSET,  // Its centre in the body's axes, from the centre of mass
    BODY3D_FIELD_PIECE_TURN,    // Its turn in the body, in degrees (as Turn)
    BODY3D_FIELD_CORNER         // SHAPE tab: corner i of a convex chosen piece is key BODY3D_FIELD_CORNER + i
} Body3dField;

// The chosen corner of the chosen convex piece (the last one dragged or typed; REMOVE CORNER removes it).
static int s_selected_corner = 0;

// The chosen piece of the selected body (the SHAPE tab's piece chips; the footprint editor edits it). Clamped to the
// body's pieces wherever it is read.
static int s_selected_piece = 0;
static char s_piece_text[80]; // "Piece 2 of 8: convex, follows <segment name>"

// Text of the read-only fields (the query hands out a pointer into these).
static char s_shape_text[32];
static char s_state_text[32];
static char s_fill_text[16];
static char s_line_text[16];

Body3d *Body3dFields_SelectedBody(void)
{
    TargetRef ref;
    return PanelShared_PrimaryOfKind(TARGET_KIND_ENTITY, &ref) ? World3d_BodyOfId(ref.as.entity, NULL) : NULL;
}

// A convex piece's shared solid (NULL for any other shape), and its corner count (0 when it has none).
static const Body3dConvex *PieceSolid(const Body3dPiece *piece)
{
    return (piece->shape == BODY3D_SHAPE_CONVEX) ? Body3dConvex_Get(piece->convex) : NULL;
}
static int CornerCount(const Body3dPiece *piece)
{
    const Body3dConvex *solid = PieceSolid(piece);
    return solid ? solid->point_count : 0;
}

// Whether the body is a single shape: one piece at its centre, in its own axes (sized as before pieces).
static bool IsSingleShape(const Body3d *body)
{
    const Body3dPiece *piece = &body->pieces[0];
    return body->piece_count == 1 && VectorMagnitude_3d(piece->offset) < 1e-5f &&
           fabsf(fabsf(piece->orientation.w) - 1.0f) < 1e-6f;
}

// Whether the body is a MATTER body: its pieces, mass and corners are derived from its cells (MatterBody_Rebuild), so
// every edit of them is refused here and made through the MATTER card instead.
static bool IsMatterBody(const Body3d *body)
{
    return body->id != INVALID_ENTITY_ID && EntityRegistry_GetMatter(body->id) != NULL;
}

// A piece's full size along its own axes: a box's extents, a sphere's diameter (in all three), a hull's footprint
// reach across x and y and its height.
static Vector3d PieceSize(const Body3dPiece *piece)
{
    return VectorScale_3d(piece->half_extents, 2.0f);
}

// The body's full size along its own axes: its single shape's (PieceSize), or the box round all its pieces.
static Vector3d BodySize(const Body3d *body)
{
    if (IsSingleShape(body))
    {
        return PieceSize(&body->pieces[0]);
    }
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    return VectorDiff_3d(high, low);
}

int Body3dFields_SelectedPiece(const Body3d *body)
{
    if (!body || body->piece_count <= 0)
    {
        return 0;
    }
    return (s_selected_piece < body->piece_count) ? (s_selected_piece < 0 ? 0 : s_selected_piece) : body->piece_count - 1;
}

void Body3dFields_SelectPiece(int index)
{
    s_selected_piece = (index < 0) ? 0 : (index >= BODY3D_MAX_PIECES ? BODY3D_MAX_PIECES - 1 : index);
}

// Read one field of the selected body; BIND_NONE without one (the card is hidden then).
static BindingValue Body3dFields_Query(int key)
{
    const Body3d *body = Body3dFields_SelectedBody();
    if (!body)
    {
        return (BindingValue){.type = BIND_NONE};
    }
    if (key >= BODY3D_FIELD_CORNER)
    {
        // A convex chosen piece's corner (piece axes, from its centre); none past its corners.
        const Body3dPiece *piece = &body->pieces[Body3dFields_SelectedPiece(body)];
        const int corner = key - BODY3D_FIELD_CORNER;
        if (corner >= CornerCount(piece))
        {
            return (BindingValue){.type = BIND_NONE};
        }
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = PieceSolid(piece)->points[corner]};
    }
    switch ((Body3dField)key)
    {
    case BODY3D_FIELD_SHAPE:
        if (IsMatterBody(body))
        {
            // The collider is derived from the cells: boxes when they merge into few enough, else one hull.
            const MatterGrid *grid = MatterGrid_Get(EntityRegistry_GetMatter(body->id)->grid);
            if (body->pieces[0].shape == BODY3D_SHAPE_CONVEX)
            {
                snprintf(s_shape_text, sizeof s_shape_text, "Matter (%d cells, hull)", grid ? grid->solid_count : 0);
            }
            else
            {
                snprintf(s_shape_text, sizeof s_shape_text, "Matter (%d cells, %d %s)", grid ? grid->solid_count : 0,
                         body->piece_count, body->piece_count == 1 ? "box" : "boxes");
            }
        }
        else if (body->piece_count > 1)
        {
            snprintf(s_shape_text, sizeof s_shape_text, "Compound (%d pieces)", body->piece_count);
        }
        else if (body->pieces[0].shape == BODY3D_SHAPE_HULL)
        {
            snprintf(s_shape_text, sizeof s_shape_text, "Hull (%d corners)", body->pieces[0].hull_count);
        }
        else if (body->pieces[0].shape == BODY3D_SHAPE_CONVEX)
        {
            snprintf(s_shape_text, sizeof s_shape_text, "Convex (%d corners)", CornerCount(&body->pieces[0]));
        }
        else
        {
            snprintf(s_shape_text, sizeof s_shape_text, "%s", body->pieces[0].shape == BODY3D_SHAPE_BOX ? "Box" : "Sphere");
        }
        return (BindingValue){.type = BIND_STRING, .as.s = s_shape_text};
    case BODY3D_FIELD_PIECE:
    {
        static const char *const names[BODY3D_SHAPE_COUNT] = {"sphere", "box", "hull", "convex"};
        const int piece = Body3dFields_SelectedPiece(body);
        const int written = snprintf(s_piece_text, sizeof s_piece_text, "Piece %d of %d: %s", piece + 1,
                                     body->piece_count, names[body->pieces[piece].shape]);
        // A piece that moves with a mesh segment names it (by its name in the mesh, or its number when unnamed).
        const MeshComponent *mesh = EntityRegistry_GetMesh(body->id);
        RenderMesh loaded;
        if (body->pieces[piece].follows_segment && written > 0 && (size_t)written < sizeof s_piece_text && mesh &&
            MeshRegistry_Get(mesh->mesh_id, &loaded) && body->pieces[piece].segment < loaded.segment_count)
        {
            const char *name = loaded.segments[body->pieces[piece].segment].name;
            if (name[0] != '\0')
            {
                snprintf(s_piece_text + written, sizeof s_piece_text - (size_t)written, ", follows %s", name);
            }
            else
            {
                snprintf(s_piece_text + written, sizeof s_piece_text - (size_t)written, ", follows segment %d",
                         body->pieces[piece].segment);
            }
        }
        return (BindingValue){.type = BIND_STRING, .as.s = s_piece_text};
    }
    case BODY3D_FIELD_PIECE_SIZE:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = PieceSize(&body->pieces[Body3dFields_SelectedPiece(body)])};
    case BODY3D_FIELD_PIECE_OFFSET:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->pieces[Body3dFields_SelectedPiece(body)].offset};
    case BODY3D_FIELD_PIECE_TURN:
        return (BindingValue){.type = BIND_VECTOR3D,
                              .as.v3 = VectorScale_3d(Quaternion_ToTurns(body->pieces[Body3dFields_SelectedPiece(body)].orientation),
                                                      BODY3D_DEGREES_PER_RADIAN)};
    case BODY3D_FIELD_SIZE:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = BodySize(body)};
    case BODY3D_FIELD_POS:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->position};
    case BODY3D_FIELD_TURN:
        return (BindingValue){.type = BIND_VECTOR3D,
                              .as.v3 = VectorScale_3d(Quaternion_ToTurns(body->orientation), BODY3D_DEGREES_PER_RADIAN)};
    case BODY3D_FIELD_VEL:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->linear_velocity};
    case BODY3D_FIELD_SPIN:
        return (BindingValue){.type = BIND_VECTOR3D, .as.v3 = body->angular_velocity};
    case BODY3D_FIELD_MASS:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->mass};
    case BODY3D_FIELD_RESTITUTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->restitution};
    case BODY3D_FIELD_FRICTION:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->friction};
    case BODY3D_FIELD_STATE:
        snprintf(s_state_text, sizeof s_state_text, "%s%s%s", body->asleep ? "asleep" : "awake",
                 body->sensor ? ", sensor" : "", body->inv_mass <= 0.0f ? ", static" : "");
        return (BindingValue){.type = BIND_STRING, .as.s = s_state_text};
    case BODY3D_FIELD_FILL:
        Colour_FormatText(body->fill_colour, s_fill_text, sizeof s_fill_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_fill_text};
    case BODY3D_FIELD_LINE:
        Colour_FormatText(body->line_colour, s_line_text, sizeof s_line_text);
        return (BindingValue){.type = BIND_STRING, .as.s = s_line_text};
    case BODY3D_FIELD_EMISSIVE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->emissive};
    case BODY3D_FIELD_GRAVITY_SCALE:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->gravity_scale};
    case BODY3D_FIELD_LINE_WIDTH:
        return (BindingValue){.type = BIND_FLOAT, .as.f = body->line_width};
    default:
        return (BindingValue){.type = BIND_NONE};
    }
}

// Make the body again from `params` (Body3d_Make works the mass properties out), keeping its id. False (the body
// unchanged) when the params are refused, so the field reverts.
static bool RebuildBody(Body3d *body, const Body3dParams *params)
{
    Body3d rebuilt;
    if (!Body3d_Make(params, &rebuilt))
    {
        return false;
    }
    rebuilt.id = body->id;
    // Its components shape it again as they did (a locked portal stays held).
    World3d_ApplyAttachedComponents(&rebuilt);
    *body = rebuilt; // Awake (Body3d_Make makes an awake body)
    return true;
}

// Give `piece` the full size `size` (as PieceSize): a box's half extents, a sphere's radius from x, a hull's height
// from z and its footprint scaled so its reach across x and y matches. False for a size that is not positive.
static bool ResizePiece(Body3dPiece *piece, Vector3d size)
{
    if (!(size.x > 0.0f) || !(size.y > 0.0f) || !(size.z > 0.0f) || !isfinite(size.x) || !isfinite(size.y) ||
        !isfinite(size.z))
    {
        return false;
    }
    Vector3d half = VectorScale_3d(size, 0.5f);
    switch (piece->shape)
    {
    case BODY3D_SHAPE_SPHERE:
        piece->half_extents = (Vector3d){half.x, half.x, half.x};
        return true;
    case BODY3D_SHAPE_BOX:
        piece->half_extents = half;
        return true;
    case BODY3D_SHAPE_CONVEX:
    {
        // Scale the corners about the piece's centre by the ratio of new to old reach on each axis.
        const Vector3d old = piece->half_extents;
        const Vector3d k = {(old.x > 0.0f) ? half.x / old.x : 1.0f, (old.y > 0.0f) ? half.y / old.y : 1.0f,
                            (old.z > 0.0f) ? half.z / old.z : 1.0f};
        // (A new shared solid from the scaled corners; the piece's old one is left to the store's collection.)
        const Body3dConvex *solid = Body3dConvex_Get(piece->convex);
        if (!solid)
        {
            return false;
        }
        Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
        for (int i = 0; i < solid->point_count; i++)
        {
            const Vector3d q = solid->points[i];
            corners[i] = (Vector3d){q.x * k.x, q.y * k.y, q.z * k.z};
        }
        piece->convex = Body3dConvex_FromPoints(corners, solid->point_count);
        piece->half_extents = half;
        return piece->convex != BODY3D_NO_CONVEX;
    }
    default:
    {
        // Scale the footprint about its centroid (at 0, 0) by the ratio of new to old reach on each axis.
        float scale_x = (piece->half_extents.x > 0.0f) ? half.x / piece->half_extents.x : 1.0f;
        float scale_y = (piece->half_extents.y > 0.0f) ? half.y / piece->half_extents.y : 1.0f;
        for (int i = 0; i < piece->hull_count; i++)
        {
            piece->hull_points[i] = (Vector2d){piece->hull_points[i].x * scale_x, piece->hull_points[i].y * scale_y};
        }
        piece->half_extents = (Vector3d){piece->half_extents.x * scale_x, piece->half_extents.y * scale_y, half.z};
        return true;
    }
    }
}

bool Body3dFields_RebuildInPlace(Body3d *body, const Body3dParams *params)
{
    Body3d rebuilt;
    if (!body || !Body3d_MakeInPlace(params, &rebuilt))
    {
        return false;
    }
    // Every reshape of a body (its fields, pieces, corners, the outline drags, FIT) comes through here: an undo step
    // while the body is still as it was.
    Undo_NoteEdit();
    rebuilt.id = body->id;
    World3d_ApplyAttachedComponents(&rebuilt);
    // The body's centre moved to its new centre of mass; its render mesh, placed from that centre, is moved back by the
    // same amount (in the body's axes) so it stays where it was drawn.
    MeshComponent *mesh = (body->id != INVALID_ENTITY_ID) ? EntityRegistry_GetMesh(body->id) : NULL;
    if (mesh)
    {
        mesh->offset = VectorDiff_3d(mesh->offset, Body3d_CentreShift(params, &rebuilt));
    }
    *body = rebuilt; // Awake (Body3d_Make makes an awake body)
    return true;
}

bool Body3dFields_Resize(Body3d *body, Vector3d size)
{
    if (!body || IsMatterBody(body) || !(size.x > 0.0f) || !(size.y > 0.0f) || !(size.z > 0.0f))
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    if (IsSingleShape(body))
    {
        // A single shape is sized as it always was.
        return ResizePiece(&params.pieces[0], size) && RebuildBody(body, &params);
    }
    // A group of pieces is scaled as a whole: the ratio of the new size to its box's on each axis.
    const Vector3d old = BodySize(body);
    if (!(old.x > 0.0f) || !(old.y > 0.0f) || !(old.z > 0.0f))
    {
        return false;
    }
    return Body3d_ScaleParams(&params, (Vector3d){size.x / old.x, size.y / old.y, size.z / old.z}) &&
           RebuildBody(body, &params);
}

int Body3dFields_ActivePiece(const Body3d *body)
{
    const Body3d *selected = Body3dFields_SelectedBody();
    if (!body || !selected || selected->id != body->id || IsMatterBody(body) || !StateManager_IsColliderViewActive())
    {
        return -1;
    }
    return Body3dFields_SelectedPiece(body);
}
Vector3d Body3dFields_BodySize(const Body3d *body)
{
    return BodySize(body);
}
Vector3d Body3dFields_PieceSize(const Body3d *body, int piece)
{
    return (body && piece >= 0 && piece < body->piece_count) ? PieceSize(&body->pieces[piece]) : ZERO_VECTOR_3D;
}
bool Body3dFields_PlacePiece(Body3d *body, int piece, Vector3d centre, Quaternion3d orientation, Vector3d size)
{
    if (!body || IsMatterBody(body) || piece < 0 || piece >= body->piece_count)
    {
        return false;
    }
    // The piece's placement in the body's axes, measured from the body's centre (its frame in the params): the world
    // offset turned back by the body's turn, and the world turn with the body's taken off.
    Body3dParams params = Body3d_ParamsOf(body);
    Body3dPiece *target = &params.pieces[piece];
    const Quaternion3d inverse = Quaternion_Conjugate(body->orientation);
    target->offset = Quaternion_RotateVector(inverse, VectorDiff_3d(centre, body->position));
    target->orientation = Quaternion_Normalize(Quaternion_Multiply(inverse, orientation));
    if (!ResizePiece(target, size))
    {
        return false;
    }
    // Held still while it is reshaped, as a dragged corner is.
    params.linear_velocity = ZERO_VECTOR_3D;
    params.angular_velocity = ZERO_VECTOR_3D;
    return Body3dFields_RebuildInPlace(body, &params);
}
bool Body3dFields_SetPieceShape(Body3dShape shape)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body || IsMatterBody(body) || shape < 0 || shape >= BODY3D_SHAPE_COUNT)
    {
        return false;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    Body3dPiece *piece = &params.pieces[Body3dFields_SelectedPiece(body)];
    if (piece->shape == shape)
    {
        return true;
    }
    const Vector3d h = piece->half_extents; // A hull's and a convex piece's are their reach: the box round them
    if (shape == BODY3D_SHAPE_CONVEX)
    {
        // A convex solid of the piece's own corners: a box's 8, a hull's footprint at both ends (its corners taken
        // evenly down to 12 when it has more, so there are at most 24), or for a ball 18 points round it (the six axis
        // directions and the twelve between pairs of them).
        Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
        int corner_count = 0;
        if (piece->shape == BODY3D_SHAPE_HULL)
        {
            const int n = piece->hull_count;
            const int kept = (n > BODY3D_MAX_CONVEX_POINTS / 2) ? BODY3D_MAX_CONVEX_POINTS / 2 : n;
            for (int i = 0; i < kept; i++)
            {
                const Vector2d q = piece->hull_points[(i * n) / kept];
                corners[corner_count++] = (Vector3d){q.x, q.y, -h.z};
                corners[corner_count++] = (Vector3d){q.x, q.y, h.z};
            }
        }
        else if (piece->shape == BODY3D_SHAPE_BOX)
        {
            for (int i = 0; i < 8; i++)
            {
                corners[corner_count++] = (Vector3d){(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z};
            }
        }
        else
        {
            const float r = h.x;
            const float d = r * 0.70710678f;
            const Vector3d round[18] = {{r, 0, 0}, {-r, 0, 0}, {0, r, 0}, {0, -r, 0}, {0, 0, r}, {0, 0, -r},
                                        {d, d, 0}, {d, -d, 0}, {-d, d, 0}, {-d, -d, 0}, {d, 0, d}, {d, 0, -d},
                                        {-d, 0, d}, {-d, 0, -d}, {0, d, d}, {0, d, -d}, {0, -d, d}, {0, -d, -d}};
            for (int i = 0; i < 18; i++)
            {
                corners[corner_count++] = round[i];
            }
        }
        // Its solid in the shared store (body3d.h).
        piece->convex = Body3dConvex_FromPoints(corners, corner_count);
        if (piece->convex == BODY3D_NO_CONVEX)
        {
            return false;
        }
    }
    else if (piece->shape == BODY3D_SHAPE_CONVEX && shape == BODY3D_SHAPE_HULL)
    {
        // From a convex solid to a prism: its corners seen along its own z, wrapped, as the footprint (through its
        // reach along z).
        const Body3dConvex *solid = Body3dConvex_Get(piece->convex);
        if (!solid)
        {
            return false;
        }
        Vector2d flat[BODY3D_MAX_CONVEX_POINTS];
        for (int i = 0; i < solid->point_count; i++)
        {
            flat[i] = (Vector2d){solid->points[i].x, solid->points[i].y};
        }
        int count = ConvexHull_2d(flat, solid->point_count, piece->hull_points);
        if (count > BODY3D_MAX_HULL_POINTS)
        {
            count = BODY3D_MAX_HULL_POINTS; // (A hull of at most 24 corners keeps its first 16; still convex)
        }
        piece->hull_count = count;
        piece->half_extents = (Vector3d){0.0f, 0.0f, h.z};
        piece->shape = shape;
        return Body3dFields_RebuildInPlace(body, &params);
    }
    else if (shape == BODY3D_SHAPE_SPHERE)
    {
        // The ball round the shape's largest half size.
        const float radius = fmaxf(h.x, fmaxf(h.y, h.z));
        piece->half_extents = (Vector3d){radius, radius, radius};
    }
    else if (shape == BODY3D_SHAPE_BOX)
    {
        piece->half_extents = h;
    }
    else
    {
        // A hull: a box's four corners, or a ball's 12-sided outline (as tall as it is wide).
        if (piece->shape == BODY3D_SHAPE_BOX)
        {
            piece->hull_count = Body3d_PieceFootprint(piece, piece->hull_points);
        }
        else
        {
            piece->hull_count = 12;
            for (int i = 0; i < 12; i++)
            {
                const float angle = (2.0f * PI * (float)i) / 12.0f;
                piece->hull_points[i] = (Vector2d){h.x * cosf(angle), h.x * sinf(angle)};
            }
        }
        piece->half_extents = (Vector3d){0.0f, 0.0f, h.z};
    }
    piece->shape = shape;
    return Body3dFields_RebuildInPlace(body, &params);
}

int Body3dFields_SelectedCorner(void)
{
    return s_selected_corner;
}

void Body3dFields_SelectCorner(int index)
{
    s_selected_corner = (index < 0) ? 0 : (index >= BODY3D_MAX_CONVEX_POINTS ? BODY3D_MAX_CONVEX_POINTS - 1 : index);
}

// Make `body` again in place with piece `piece`'s convex solid made of corners[0 .. count), when that solid keeps all
// `count` corners (none dropped as no longer a true corner, merged with another, or flattened away), with its motion
// stopped; false (the body unchanged) otherwise. The corners are the piece's own (its axes, from its centre); the
// solid comes from the shared store (body3d.h).
static bool RebuildWithCorners(Body3d *body, int piece, const Vector3d *corners, int count)
{
    Body3dParams params = Body3d_ParamsOf(body);
    params.pieces[piece].convex = Body3dConvex_FromPoints(corners, count);
    if (params.pieces[piece].convex == BODY3D_NO_CONVEX)
    {
        return false;
    }
    params.linear_velocity = ZERO_VECTOR_3D;
    params.angular_velocity = ZERO_VECTOR_3D;
    Body3d test;
    if (!Body3d_MakeInPlace(&params, &test) || CornerCount(&test.pieces[piece]) != count)
    {
        return false;
    }
    return Body3dFields_RebuildInPlace(body, &params);
}

// The corners of piece `piece` of `body` into out[] (at most BODY3D_MAX_CONVEX_POINTS); returns how many (0 when it is
// not a convex piece).
static int CopyCorners(const Body3d *body, int piece, Vector3d out[BODY3D_MAX_CONVEX_POINTS])
{
    const Body3dConvex *solid = PieceSolid(&body->pieces[piece]);
    const int count = solid ? solid->point_count : 0;
    for (int i = 0; i < count; i++)
    {
        out[i] = solid->points[i];
    }
    return count;
}

bool Body3dFields_SetCorner(Body3d *body, int piece, int corner, Vector3d point)
{
    if (!body || IsMatterBody(body) || piece < 0 || piece >= body->piece_count || corner < 0 ||
        corner >= CornerCount(&body->pieces[piece]) || !isfinite(point.x) || !isfinite(point.y) || !isfinite(point.z))
    {
        return false;
    }
    Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
    const int count = CopyCorners(body, piece, corners);
    corners[corner] = point;
    return RebuildWithCorners(body, piece, corners, count);
}

int Body3dFields_AddCornerAt(Body3d *body, int piece, Vector3d point)
{
    const Body3dConvex *convex = (body && !IsMatterBody(body) && piece >= 0 && piece < body->piece_count)
                                     ? PieceSolid(&body->pieces[piece])
                                     : NULL;
    if (!convex || convex->point_count >= BODY3D_MAX_CONVEX_POINTS || !isfinite(point.x) || !isfinite(point.y) ||
        !isfinite(point.z))
    {
        return -1;
    }
    // The face `point` lies on: the one whose plane it is nearest (a point on the surface is on its plane, and inside
    // every other face's).
    int face = 0;
    float nearest = INFINITY;
    for (int f = 0; f < convex->face_count; f++)
    {
        const Vector3d normal = Body3d_ConvexFaceNormal(convex, f);
        const Vector3d on_face = convex->points[convex->face_index[convex->face_first[f]]];
        const float distance = fabsf(VectorDot_3d(normal, VectorDiff_3d(point, on_face)));
        if (distance < nearest)
        {
            nearest = distance;
            face = f;
        }
    }
    // A corner on a face would not be a true corner (the solid would drop it), so it is pulled outward along the
    // face's normal by a fifth of the piece's smallest reach.
    const Vector3d h = body->pieces[piece].half_extents;
    const float lift = 0.2f * fmaxf(fminf(h.x, fminf(h.y, h.z)), 0.01f);
    Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
    int corner_count = CopyCorners(body, piece, corners);
    corners[corner_count++] = VectorSum_3d(point, VectorScale_3d(Body3d_ConvexFaceNormal(convex, face), lift));
    if (!RebuildWithCorners(body, piece, corners, corner_count))
    {
        return -1;
    }
    Body3dFields_SelectCorner(corner_count - 1);
    return corner_count - 1;
}

bool Body3dFields_RemoveCornerAt(Body3d *body, int piece, int corner)
{
    Vector3d corners[BODY3D_MAX_CONVEX_POINTS];
    int count = (body && !IsMatterBody(body) && piece >= 0 && piece < body->piece_count)
                    ? CopyCorners(body, piece, corners)
                    : 0;
    if (count <= 4 || corner < 0 || corner >= count)
    {
        return false; // A solid needs at least four corners
    }
    for (int i = corner; i + 1 < count; i++)
    {
        corners[i] = corners[i + 1];
    }
    count--;
    // The rest must still span a solid of all their corners (removing one can leave another inside the rest).
    if (!RebuildWithCorners(body, piece, corners, count))
    {
        return false;
    }
    Body3dFields_SelectCorner(corner > 0 ? corner - 1 : 0);
    return true;
}

bool Body3dFields_AddCorner(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    const int piece = Body3dFields_SelectedPiece(body);
    const Body3dConvex *convex = (body && !IsMatterBody(body)) ? PieceSolid(&body->pieces[piece]) : NULL;
    if (!convex)
    {
        return false;
    }
    // The new corner pulls the middle of the largest face outward (Body3dFields_AddCornerAt).
    int largest = 0;
    float largest_area = -1.0f;
    for (int f = 0; f < convex->face_count; f++)
    {
        const int first = convex->face_first[f];
        const int count = convex->face_first[f + 1] - first;
        Vector3d area = ZERO_VECTOR_3D;
        for (int k = 1; k + 1 < count; k++)
        {
            const Vector3d a = convex->points[convex->face_index[first]];
            area = VectorSum_3d(area, VectorCross_3d(VectorDiff_3d(convex->points[convex->face_index[first + k]], a),
                                                     VectorDiff_3d(convex->points[convex->face_index[first + k + 1]], a)));
        }
        if (VectorMagnitude_3d(area) > largest_area)
        {
            largest_area = VectorMagnitude_3d(area);
            largest = f;
        }
    }
    const int first = convex->face_first[largest];
    const int count = convex->face_first[largest + 1] - first;
    Vector3d middle = ZERO_VECTOR_3D;
    for (int k = 0; k < count; k++)
    {
        middle = VectorSum_3d(middle, convex->points[convex->face_index[first + k]]);
    }
    middle = VectorScale_3d(middle, 1.0f / (float)count);
    return Body3dFields_AddCornerAt(body, piece, middle) >= 0;
}

bool Body3dFields_RemoveCorner(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    const int piece = Body3dFields_SelectedPiece(body);
    const int count = (body && !IsMatterBody(body)) ? CornerCount(&body->pieces[piece]) : 0;
    const int corner = (s_selected_corner < count) ? s_selected_corner : count - 1;
    return Body3dFields_RemoveCornerAt(body, piece, corner);
}

bool Body3dFields_AddPiece(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body || IsMatterBody(body) || body->piece_count >= BODY3D_MAX_EDIT_PIECES)
    {
        return false;
    }
    // A small box just beyond the body's +x side, so it is plain to see; then it is the chosen piece.
    Vector3d low, high;
    Body3d_LocalBounds(body, &low, &high);
    Body3dParams params = Body3d_ParamsOf(body);
    params.pieces[params.piece_count] = (Body3dPiece){.shape = BODY3D_SHAPE_BOX,
                                                       .half_extents = {0.25f, 0.25f, 0.25f},
                                                       .offset = {high.x + 0.25f, 0.0f, 0.0f},
                                                       .orientation = IDENTITY_QUATERNION};
    params.piece_count++;
    if (!Body3dFields_RebuildInPlace(body, &params))
    {
        return false;
    }
    Body3dFields_SelectPiece(body->piece_count - 1);
    return true;
}

bool Body3dFields_RemovePiece(void)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body || IsMatterBody(body) || body->piece_count <= 1)
    {
        return false; // A body keeps at least one piece
    }
    const int index = Body3dFields_SelectedPiece(body);
    Body3dParams params = Body3d_ParamsOf(body);
    for (int i = index; i + 1 < params.piece_count; i++)
    {
        params.pieces[i] = params.pieces[i + 1];
    }
    params.piece_count--;
    if (!Body3dFields_RebuildInPlace(body, &params))
    {
        return false;
    }
    Body3dFields_SelectPiece(index > 0 ? index - 1 : 0);
    return true;
}

// Apply an edit to the selected body; false (the field reverts) for a wrong type, an invalid value or no body.
static bool Body3dFields_Write(int key, BindingValue value)
{
    Body3d *body = Body3dFields_SelectedBody();
    if (!body)
    {
        return false;
    }
    // A matter body's size, mass and pieces come from its cells: those fields refuse (the field reverts).
    if (IsMatterBody(body) && (key >= BODY3D_FIELD_CORNER || key == BODY3D_FIELD_SIZE || key == BODY3D_FIELD_MASS ||
                               key == BODY3D_FIELD_PIECE_SIZE || key == BODY3D_FIELD_PIECE_OFFSET ||
                               key == BODY3D_FIELD_PIECE_TURN))
    {
        return false;
    }
    if (key >= BODY3D_FIELD_CORNER)
    {
        // A typed corner: the same rules as a dragged one (it must stay a corner of a convex solid).
        const int corner = key - BODY3D_FIELD_CORNER;
        if (value.type != BIND_VECTOR3D || !Body3dFields_SetCorner(body, Body3dFields_SelectedPiece(body), corner, value.as.v3))
        {
            return false;
        }
        Body3dFields_SelectCorner(corner);
        return true;
    }
    Body3dParams params = Body3d_ParamsOf(body);
    switch ((Body3dField)key)
    {
    case BODY3D_FIELD_SIZE:
        return value.type == BIND_VECTOR3D && Body3dFields_Resize(body, value.as.v3);
    case BODY3D_FIELD_PIECE_SIZE:
    case BODY3D_FIELD_PIECE_OFFSET:
    case BODY3D_FIELD_PIECE_TURN:
    {
        // The chosen piece, made again in place: the other pieces stay where they are in the world.
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        Body3dPiece *piece = &params.pieces[Body3dFields_SelectedPiece(body)];
        if (key == BODY3D_FIELD_PIECE_SIZE && !ResizePiece(piece, value.as.v3))
        {
            return false;
        }
        if (key == BODY3D_FIELD_PIECE_OFFSET)
        {
            piece->offset = value.as.v3;
        }
        if (key == BODY3D_FIELD_PIECE_TURN)
        {
            piece->orientation = Quaternion_FromTurns(VectorScale_3d(value.as.v3, 1.0f / BODY3D_DEGREES_PER_RADIAN));
        }
        return Body3dFields_RebuildInPlace(body, &params);
    }
    case BODY3D_FIELD_TURN:
        // Degrees in, a unit quaternion out; Body3d_Make refuses non-finite numbers, so the field reverts on those.
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        params.orientation = Quaternion_FromTurns(VectorScale_3d(value.as.v3, 1.0f / BODY3D_DEGREES_PER_RADIAN));
        return RebuildBody(body, &params);
    case BODY3D_FIELD_POS:
    case BODY3D_FIELD_VEL:
    case BODY3D_FIELD_SPIN:
        if (value.type != BIND_VECTOR3D)
        {
            return false;
        }
        if (key == BODY3D_FIELD_POS)
        {
            params.position = value.as.v3;
        }
        else if (key == BODY3D_FIELD_VEL)
        {
            params.linear_velocity = value.as.v3;
        }
        else
        {
            params.angular_velocity = value.as.v3;
        }
        return RebuildBody(body, &params); // Validates the numbers; the mass properties come out the same
    case BODY3D_FIELD_MASS:
    case BODY3D_FIELD_RESTITUTION:
    case BODY3D_FIELD_FRICTION:
        if (value.type != BIND_FLOAT)
        {
            return false;
        }
        if (key == BODY3D_FIELD_MASS)
        {
            params.mass = value.as.f;
        }
        else if (key == BODY3D_FIELD_RESTITUTION)
        {
            params.restitution = value.as.f;
        }
        else
        {
            params.friction = value.as.f;
        }
        return RebuildBody(body, &params);
    case BODY3D_FIELD_FILL:
    case BODY3D_FIELD_LINE:
    {
        // The look changes nothing in the physics: set in place, no rebuild.
        ColourRgba colour;
        if (value.type != BIND_STRING || !Colour_ParseText(value.as.s, &colour))
        {
            return false;
        }
        *(key == BODY3D_FIELD_FILL ? &body->fill_colour : &body->line_colour) = colour;
        return true;
    }
    case BODY3D_FIELD_EMISSIVE:
        if (value.type != BIND_FLOAT || !(value.as.f >= 0.0f) || value.as.f > NEWTONOID_MAX_EMISSIVE)
        {
            return false;
        }
        body->emissive = value.as.f;
        return true;
    case BODY3D_FIELD_GRAVITY_SCALE:
        // Any finite scale, as a 2D entity's (negative reverses the pull); it acts from the next step, so wake it.
        if (value.type != BIND_FLOAT || !isfinite(value.as.f))
        {
            return false;
        }
        body->gravity_scale = value.as.f;
        Body3d_Wake(body);
        return true;
    case BODY3D_FIELD_LINE_WIDTH:
        // The look only: set in place (0 hides the outline).
        if (value.type != BIND_FLOAT || !(value.as.f >= 0.0f) || value.as.f > NEWTONOID_MAX_LINE_WIDTH)
        {
            return false;
        }
        body->line_width = value.as.f;
        return true;
    default:
        return false; // Read-only
    }
}

UIBinding Body3dFields_ResolveBinding(const char *binding_string)
{
    static const struct
    {
        const char *name;
        Body3dField key;
        BindingValueType type;
        bool writable;
    } bindings[] = {
        {"sm.body.shape", BODY3D_FIELD_SHAPE, BIND_STRING, false},
        {"sm.body.size", BODY3D_FIELD_SIZE, BIND_VECTOR3D, true},
        {"sm.body.pos", BODY3D_FIELD_POS, BIND_VECTOR3D, true},
        {"sm.body.turn", BODY3D_FIELD_TURN, BIND_VECTOR3D, true},
        {"sm.body.vel", BODY3D_FIELD_VEL, BIND_VECTOR3D, true},
        {"sm.body.spin", BODY3D_FIELD_SPIN, BIND_VECTOR3D, true},
        {"sm.body.mass", BODY3D_FIELD_MASS, BIND_FLOAT, true},
        {"sm.body.restitution", BODY3D_FIELD_RESTITUTION, BIND_FLOAT, true},
        {"sm.body.friction", BODY3D_FIELD_FRICTION, BIND_FLOAT, true},
        {"sm.body.state", BODY3D_FIELD_STATE, BIND_STRING, false},
        {"sm.body.fill", BODY3D_FIELD_FILL, BIND_STRING, true},
        {"sm.body.line", BODY3D_FIELD_LINE, BIND_STRING, true},
        {"sm.body.emissive", BODY3D_FIELD_EMISSIVE, BIND_FLOAT, true},
        {"sm.body.gravity_scale", BODY3D_FIELD_GRAVITY_SCALE, BIND_FLOAT, true},
        {"sm.body.line_width", BODY3D_FIELD_LINE_WIDTH, BIND_FLOAT, true},
        {"sm.body.piece", BODY3D_FIELD_PIECE, BIND_STRING, false},
        {"sm.body.piece_size", BODY3D_FIELD_PIECE_SIZE, BIND_VECTOR3D, true},
        {"sm.body.piece_offset", BODY3D_FIELD_PIECE_OFFSET, BIND_VECTOR3D, true},
        {"sm.body.piece_turn", BODY3D_FIELD_PIECE_TURN, BIND_VECTOR3D, true},
    };
    // The convex corner rows: "sm.body.corner<i>", i = 0 .. BODY3D_MAX_CONVEX_POINTS - 1.
    int corner = -1;
    if (binding_string && sscanf(binding_string, "sm.body.corner%d", &corner) == 1 && corner >= 0 &&
        corner < BODY3D_MAX_CONVEX_POINTS)
    {
        return (UIBinding){
            .kind = UI_BIND_SRC_QUERY,
            .query = Body3dFields_Query,
            .query_key = BODY3D_FIELD_CORNER + corner,
            .value_type = BIND_VECTOR3D,
            .write = Body3dFields_Write,
            .write_key = BODY3D_FIELD_CORNER + corner,
        };
    }
    for (size_t i = 0; binding_string && i < sizeof bindings / sizeof bindings[0]; i++)
    {
        if (!strcmp(binding_string, bindings[i].name))
        {
            return (UIBinding){
                .kind = UI_BIND_SRC_QUERY,
                .query = Body3dFields_Query,
                .query_key = (int)bindings[i].key,
                .value_type = bindings[i].type,
                .write = bindings[i].writable ? Body3dFields_Write : NULL,
                .write_key = (int)bindings[i].key,
            };
        }
    }
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}
