// /**********************************************************************************************
//  *
//     INCLUDES/DEFINITIONS
//  *
//  **********************************************************************************************/

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "math/affine_space_ops.h"

// //----------------------------------------------------------------------------------
// // Module Variables Definition (local)
// //----------------------------------------------------------------------------------

void Frame_CentreBounds(Frame2d *frame, Vector2d local_point)
{
    if (!frame)
        return;
    Vector2d extent = Frame_CalcExtent_Local(frame);
    // Projecting local point coordinates onto the parent space basis lines
    frame->local_min = VectorSum_2d(local_point, VectorScale_2d(extent, -0.5f));
    frame->local_max = VectorSum_2d(local_point, VectorScale_2d(extent, 0.5f));
}

Vector2d Frame_TransformPoint_ToParent(Vector2d local_point, const Frame2d *frame)
{
    if (!frame)
        return local_point;

    // Projecting local point coordinates onto the parent space basis lines
    Vector2d u_part = VectorScale_2d(frame->basis.u, local_point.x);
    Vector2d v_part = VectorScale_2d(frame->basis.v, local_point.y);

    return VectorSum_2d(frame->origin_in_parent, VectorSum_2d(u_part, v_part));
}

Vector2d Frame_TransformPoint_FromParent(Vector2d parent_point, const Frame2d *frame)
{
    if (!frame)
        return parent_point;

    // Shift the vector relative to our local origin position
    Vector2d relative_pos = VectorDiff_2d(parent_point, frame->origin_in_parent);

    // Project onto our basis vectors via a 2D Dot Product operation
    // (Assumes basis vectors are orthonormal: unit length and perpendicular)
    Vector2d local_point;
    local_point.x = VectorDot_2d(relative_pos, frame->basis.u);
    local_point.y = VectorDot_2d(relative_pos, frame->basis.v);

    return local_point;
}

// Gets the matrix that transforms a vector from this child (Source) frame directly into its parent (Destination) frame.
Matrix3x3 MtxTransform_GetLocalToParent(Frame2d frame)
{
    // The child's basis vectors and origin are in the parent's (destination) space. We just pack them directly.
    return (Matrix3x3){
        .col1 = {frame.basis.u.x, frame.basis.u.y, 0.0f},
        .col2 = {frame.basis.v.x, frame.basis.v.y, 0.0f},
        .col3 = {frame.origin_in_parent.x, frame.origin_in_parent.y, 1.0f},
    };
}

// Every object in your hierarchy needs a matrix that describes its position, rotation, and scale relative to its immediate parent.
Matrix3x3 MtxTransform_BuildLocalToParent(Vector2d origin_in_parent, float rotation_radians, Vector2d scale)
{
    // Compute local basis vectors using rotation and scale
    Basis2d basis = Basis_BuildLocalToParent(origin_in_parent, rotation_radians, scale);

    Frame2d object_frame = {
        .basis = basis,
        .origin_in_parent = origin_in_parent};

    // This matrix maps Child coordinates into Parent coordinates
    return MtxTransform_GetLocalToParent(object_frame);
}

// Shared basis construction: builds the local u/v axes from a rotation angle and
// non-uniform scale. All rotation-derived basis code routes through this helper.
Basis2d Basis_BuildFromRotationScale(float rotation_radians, Vector2d scale)
{
    float cos_r = cosf(rotation_radians);
    float sin_r = sinf(rotation_radians);

    return (Basis2d){
        .u = {cos_r * scale.x, sin_r * scale.x},
        .v = {-sin_r * scale.y, cos_r * scale.y}};
}

// Every object in your hierarchy needs a matrix that describes its position, rotation, and scale relative to its immediate parent.
Basis2d Basis_BuildLocalToParent(Vector2d origin_in_parent, float rotation_radians, Vector2d scale)
{
    // Origin belongs to the frame, not the basis; reuse the shared rotation/scale builder.
    (void)origin_in_parent;
    return Basis_BuildFromRotationScale(rotation_radians, scale);
}

// Validate a basis and normalize its orientation while preserving axis magnitudes.
bool Basis2d_NormaliseAndValidate(Basis2d requested, Basis2d *out_basis)
{
    const float epsilon = 0.0001f;
    if (!out_basis)
    {
        return false;
    }

    *out_basis = IDENTITY_BASIS_2D;

    float u_magnitude = VectorMagnitude_2d(requested.u);
    float v_magnitude = VectorMagnitude_2d(requested.v);
    if (u_magnitude < epsilon || v_magnitude < epsilon)
    {
        return false;
    }

    Basis2d normalised = requested;
    float determinant = (normalised.u.x * normalised.v.y) -
                       (normalised.u.y * normalised.v.x);
    if (fabsf(determinant) < epsilon)
    {
        Vector2d u_unit = VectorScale_2d(normalised.u, 1.0f / u_magnitude);
        normalised.v = (Vector2d){-u_unit.y * v_magnitude, u_unit.x * v_magnitude};
        determinant = (normalised.u.x * normalised.v.y) -
                      (normalised.u.y * normalised.v.x);
    }

    if (determinant < 0.0f)
    {
        normalised.v = VectorScale_2d(normalised.v, -1.0f);
    }

    *out_basis = normalised;
    return true;
}

// Assumes both frames are in the same parent space. This is a common case for sibling objects in a hierarchy.
Matrix3x3 MtxTransform_CalcSiblingToSibling_Mtx(Matrix3x3 source_mtx, Matrix3x3 destination_mtx)
{
    // Invert the destination matrix to get the path from Parent -> Destination sibling
    Matrix3x3 inv_dest_mtx = MatrixInvert_3x3(destination_mtx);
    // Combine them (Right-to-Left): Source -> Parent -> Destination
    return MatrixMultiply_3x3_3x3(inv_dest_mtx, source_mtx);
}

// Assumes both frames are in the same parent space. This is a common case for sibling objects in a hierarchy.
Matrix3x3 MtxTransform_CalcSiblingToSibling_Frame(Frame2d source, Frame2d destination)
{
    // Turn both frames into standard parent-relative matrices
    Matrix3x3 source_matrix = MtxTransform_GetLocalToParent(source);
    Matrix3x3 dest_matrix = MtxTransform_GetLocalToParent(destination);

    return MtxTransform_CalcSiblingToSibling_Mtx(source_matrix, dest_matrix);
}

// Assumes frames are in a hierarchy of destination <-> middle <-> source.
Matrix3x3 MtxTransform_CalcChainToAncestor_Frame(Frame2d source, Frame2d middle)
{
    // Step up from deep child to middle parent space
    Matrix3x3 source_to_middle = MtxTransform_GetLocalToParent(source);

    // Step up from middle parent space to grandparent (destination) space
    Matrix3x3 middle_to_destination = MtxTransform_GetLocalToParent(middle);

    // Combine right-to-left: Source -> Middle -> Destination
    return MatrixMultiply_3x3_3x3(middle_to_destination, source_to_middle);
}

// Basis2d BasisTransform_CalcChainToAncestor_Basis(Basis2d source, Basis2d middle)
// {
//     // Step up from deep child to middle parent space
//     Basis2d basis_tfrm = {
//         .u = (middle.u.x * source.u.x) + (middle.u.x * source.u.y),
//         .v = (middle.v, source.v.x), VectorScale_2d(middle.v, source.v.y))};
//     Matrix2x2 basis_matrix = {
//         {M_ui_to_pixel.col1.x, M_ui_to_pixel.col1.y},
//         {M_ui_to_pixel.col2.x, M_ui_to_pixel.col2.y}};
//     Matrix3x3 source_to_middle = MtxTransform_GetLocalToParent(source);

//     // Step up from middle parent space to grandparent (destination) space
//     Matrix3x3 middle_to_destination = MtxTransform_GetLocalToParent(middle);

Vector2d Frame_GetBasisScaling(Basis2d source, Basis2d destination)
{
    float source_u_magnitude = VectorMagnitude_2d(source.u);
    float source_v_magnitude = VectorMagnitude_2d(source.v);
    float destination_u_magnitude = VectorMagnitude_2d(destination.u);
    float destination_v_magnitude = VectorMagnitude_2d(destination.v);

    Vector2d scale = {0.0f, 0.0f};
    if ((source_u_magnitude > 0.0f) && (source_v_magnitude > 0.0f))
    {
        scale.x = destination_u_magnitude / source_u_magnitude;
        scale.y = destination_v_magnitude / source_v_magnitude;
    }

    return scale;
}

Vector2d Frame_CalcExtent_Local(const Frame2d *frame)
{
    if (!frame)
    {
        return ZERO_VECTOR_2D;
    }
    // Pure Cartesian bounding math: Max minus Min.
    // E.g., If min is -50 and max is 50, extent is 50 - (-50) = 100.
    Vector2d extent;
    extent.x = frame->local_max.x - frame->local_min.x;
    extent.y = frame->local_max.y - frame->local_min.y;

    return extent;
}

Vector2d Frame_GetTopLeft_Local(const Frame2d *frame)
{
    if (!frame)
        return ZERO_VECTOR_2D;

    // In a Cartesian system (+Y is Up):
    // The leftmost point is local_min.x
    // The topmost point is local_max.y
    Vector2d top_left = {frame->local_min.x, frame->local_max.y};

    return top_left;
}

Matrix2x2 Frame_CalcAABB_Local(const Frame2d *frame)
{
    if (!frame)
        return INFINITY_MATRIX_2x2;

    Vector2d corners[2] = {frame->local_min, frame->local_max};
    return AABB2d_FromPoints(corners, 2);
}

Vector2d Frame_CalcTopLeft_InParent(const Frame2d *frame)
{
    if (!frame)
        return ZERO_VECTOR_2D;

    // Get the local coordinate of the corner
    Vector2d local_tl = Frame_GetTopLeft_Local(frame);

    // Project it into parent space using the basis and origin
    Vector2d u_part = VectorScale_2d(frame->basis.u, local_tl.x);
    Vector2d v_part = VectorScale_2d(frame->basis.v, local_tl.y);

    Vector2d combined_basis = VectorSum_2d(u_part, v_part);
    return VectorSum_2d(frame->origin_in_parent, combined_basis);
}

Matrix2x2 Frame_CalcExtents_InParent(const Frame2d *frame)
{
    if (!frame)
        return INFINITY_MATRIX_2x2;

    // Calculate the extent in local coordinates
    Vector2d local_extent = Frame_CalcExtent_Local(frame);

    // Project the local extent into parent space using the basis vectors
    Vector2d u_part = VectorScale_2d(frame->basis.u, local_extent.x);
    Vector2d v_part = VectorScale_2d(frame->basis.v, local_extent.y);

    return (Matrix2x2){u_part, v_part};
}

Matrix2x2 Frame_CalcAABB_InParent(const Frame2d *frame)
{
    if (!frame)
        return INFINITY_MATRIX_2x2;

    // Define the 4 local corners of the frame
    Vector2d local_corners[4] = {
        {frame->local_min.x, frame->local_min.y}, // Bottom-Left
        {frame->local_max.x, frame->local_min.y}, // Bottom-Right
        {frame->local_min.x, frame->local_max.y}, // Top-Left
        {frame->local_max.x, frame->local_max.y}  // Top-Right
    };

    // Transform all corners to parent space, then let the shared AABB helper
    // compute the tight bounds instead of duplicating the min/max expansion loop.
    Vector2d transformed_corners[4];
    for (int i = 0; i < 4; i++)
    {
        transformed_corners[i] = Frame_TransformPoint_ToParent(local_corners[i], frame);
    }

    return AABB2d_FromPoints(transformed_corners, 4);
}

bool Frame_ContainsPoint_InParent(Vector2d parent_point, const Frame2d *frame)
{
    if (!frame)
        return false;

    // Push the point down into local reality coordinates
    Vector2d local_p = Frame_TransformPoint_FromParent(parent_point, frame);

    // Simple, clean bounding checks against Cartesian limits
    return (local_p.x >= frame->local_min.x && local_p.x <= frame->local_max.x &&
            local_p.y >= frame->local_min.y && local_p.y <= frame->local_max.y);
}

bool Frame_ContainsPoint_Local(Vector2d local_point, const Frame2d *frame)
{
    if (!frame)
        return false;

    // Simple, clean bounding checks against Cartesian limits
    return (local_point.x >= frame->local_min.x && local_point.x <= frame->local_max.x &&
            local_point.y >= frame->local_min.y && local_point.y <= frame->local_max.y);
}

//     Vector2d origin = CalcSpaceOriginFromCenter(space, center);
//     Vector2d corners[4] = {
//         origin,
//         VectorSum_2d(origin, VectorScale_2d(space->system.basis.u, (float)space->columns)),
//         VectorSum_2d(VectorSum_2d(origin, VectorScale_2d(space->system.basis.u, (float)space->columns)), VectorScale_2d(space->system.basis.v, (float)space->rows)),
//         VectorSum_2d(origin, VectorScale_2d(space->system.basis.v, (float)space->rows)),
//     };

//    // Total units are deterministic from requested i/j resolution.
//    int totalUnits = (int)(space.stepsU * space.stepsV);

//    Vector2d origin = CalcSpaceOriginFromCenter(space, center);
//    Vector2d corners[4] = {
//       origin,
//       VectorSum_2d(origin, VectorScale_2d(space->basis.u, space->resolution_ixj.x)),
//       VectorSum_2d(VectorSum_2d(origin, VectorScale_2d(space->basis.u, space->resolution_ixj.x)), VectorScale_2d(space->basis.v, space->resolution_ixj.y)),
//       VectorSum_2d(origin, VectorScale_2d(space->basis.v, space->resolution_ixj.y)),
//    };

//       Cell cell = {0}; // Create a new cell and initialize it to zero

// // This function creates a footprint surface that represents the area of effect of an object based on its surface and the coordinate space's basis vectors.
// // It calculates the bounding box of the object's surface in world coordinates, determines which cells in the coordinate space it overlaps with, and then creates a rectangular surface that encompasses all those cells.
// // The object offset parameter allows you to specify the world coordinates of the object's center, which is necessary to correctly position the footprint in the coordinate space. Provide a zero vector if the object's surface vertices are already in world coordinates.
// void CalcSnappedAABB_Vertices(Vector2d *object_surface_vertices, int object_surface_vertices_count, Vector2d object_offset, Basis2d space_basis, Vector2d out_vertices[4])
// {
//    // Correctly extract the physical grid cell size from the basis
//    float cell_w = sqrtf(space_basis.u.x * space_basis.u.x +
//                         space_basis.u.y * space_basis.u.y);
//    float cell_h = sqrtf(space_basis.v.x * space_basis.v.x +
//                         space_basis.v.y * space_basis.v.y);

//    // Create a 4-corner bounding rectangle that perfectly encapsulates
//    // every single cell the object is partially or fully occupying.
//    //LArray footprint_vertices = MakeLArray(4, sizeof(Vector2d));

