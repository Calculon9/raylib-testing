/**********************************************************************************************
*
BODY 3D MODULE
*
A rigid body of the 3D engine (the 3D counterpart of Newtonoid2d): a sphere or a box with a position, an orientation
(unit quaternion), linear and angular velocity, and its mass properties. Z is up, as everywhere in 3D (cvectors3d.h).
Bodies live in their world's World3d (world/world3d.h), which integrates and collides them.
*
Mass properties: a body stores its inverse mass and the inverse of its inertia about its own axes (a sphere's and a
box's inertia tensors are diagonal in their own axes). The world-space inverse inertia is R * diag * R^T for the
body's rotation R (Body3d_WorldInverseInertia). A static body has zero inverse mass and inertia.
*
**********************************************************************************************/
#ifndef BODY3D_H
#define BODY3D_H

#include <stdbool.h>
#include "common/common.h"     // ColourRgba
#include "math/cvectors3d.h"

// The shape of a body.
typedef enum Body3dShape
{
    BODY3D_SHAPE_SPHERE = 0,
    BODY3D_SHAPE_BOX,
    BODY3D_SHAPE_COUNT
} Body3dShape;

typedef struct Body3d
{
    Body3dShape shape;
    Vector3d half_extents; // BOX: half its size along its own x, y, z axes. SPHERE: x is the radius (y, z unused)
    Vector3d position;     // Centre, world-local
    Quaternion3d orientation;
    Vector3d linear_velocity;  // World-local units per second
    Vector3d angular_velocity; // Radians per second about the world-local axes
    float inv_mass;            // 0 = static
    Vector3d inv_inertia_local; // Inverse inertia about the body's own axes (diagonal); 0 = static
    float restitution;          // 0 .. 1
    float friction;             // Coulomb coefficient, >= 0
    ColourRgba fill_colour;
    ColourRgba line_colour;
} Body3d;

// Settings of a new body.
typedef struct Body3dParams
{
    Body3dShape shape;
    Vector3d half_extents; // As in Body3d
    Vector3d position;
    Quaternion3d orientation;
    Vector3d linear_velocity;
    Vector3d angular_velocity;
    float mass;            // > 0, or 0 for a static body
    float restitution;
    float friction;
    ColourRgba fill_colour;
    ColourRgba line_colour;
} Body3dParams;

// A body from its params, with its mass properties worked out from the shape (a solid sphere: I = 2/5 m r^2; a solid
// box: I = m/3 (b^2 + c^2) about each axis for half extents a, b, c). False (and *out untouched) when the shape, a
// size, the mass or a material value is invalid or not finite.
bool Body3d_Make(const Body3dParams *params, Body3d *out);

// The body's world-space inverse inertia tensor: R * diag(inv_inertia_local) * R^T.
Basis3d Body3d_WorldInverseInertia(const Body3d *body);

// The bounding radius of the body about its centre (a sphere's radius, a box's half diagonal).
float Body3d_BoundingRadius(const Body3d *body);

// The eight corners of a box (world-local), in the order of the bits of the index: bit 0 picks +x, bit 1 +y and bit 2
// +z of its own axes (index 0 is the -x -y -z corner). A sphere fills nothing and returns false.
bool Body3d_BoxCorners(const Body3d *body, Vector3d out_corners[8]);

// Velocity of the body's material at the world-local point `point` (linear plus angular x arm).
Vector3d Body3d_PointVelocity(const Body3d *body, Vector3d point);

// Apply the impulse `impulse` at the world-local point `point` (no effect on a static body).
void Body3d_ApplyImpulse(Body3d *body, Vector3d impulse, Vector3d point, const Basis3d *world_inv_inertia);

#endif // BODY3D_H
