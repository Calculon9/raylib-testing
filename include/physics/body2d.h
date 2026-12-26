/**********************************************************************************************
*
BODY2D MODULE
*
**********************************************************************************************/
#ifndef BODY2D_H
#define BODY2D_H
#include "common/common.h"
#include "entities/entity_flags.h"
#include "math/cvectors2d.h"
#include "math/geometry.h"
#include "memory/cmemory.h"
#include "physics/collider2d.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------

// Seconds a body must stay quiet before it falls asleep. Shared so persistence can keep a loaded awake body's timer
// strictly below it (a timer at or above it would put the body to sleep on the first tick).
#define BODY2D_TIME_TO_SLEEP 0.3f

// DEFAULT COLOURS
#define COLOUR_LINE_DEFAULT COLOUR_GAME_INK_RGBA
#define COLOUR_FILL_DEFAULT COLOUR_GAME_TERRACOTTA_RGBA

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

// 2D Object with Newtonian properties; mass, position, velocity, acceleration, momentum
// CACHE-OPTIMIZED LAYOUT: Hot fields (physics update) grouped at start for L1 cache efficiency
// Default downward acceleration (units/sec^2) of an airborne body's height: a new world's height_gravity. Separate from
// the world's in-plane gravity, which pulls along the ground plane (a side-view world) rather than up and down.
#define BODY2D_HEIGHT_GRAVITY 9.8f

typedef struct Body2d
{
    // ============================================================================
    // HOT FIELDS - Physics Update (accessed every frame, ~72 bytes, fits 2 cache lines)
    // ============================================================================
    Vector2d anchor_position; // Authoritative position used by physics, collision, and rendering
    Vector2d velocity;      // Linear velocity (units/sec)
    Vector2d acceleration;  // Linear acceleration (units/sec²)
    Vector2d momentum;      // Linear momentum (mass × velocity)
    float mass;             // Object mass (kg)
    float inverse_mass;     // 1.0f / mass (0.0f if static)
    float restitution;      // Normal contact coefficient in the inclusive range [0, 1]
    float friction;         // Tangential contact coefficient, zero or greater
    float sleep_timer;      // Tracks consecutive frames where kinetic energy is below a threshold
    // Height above the ground (2.5D). Collision stays 2D on the footprint; z and the entity's visual height only decide
    // whether two overlapping footprints are at the same height (see World2d_DetectPair). 0 = on the ground, as before.
    float z;                // Height of the body's base above the ground (world units, >= 0)
    float vz;               // Vertical speed (units/sec, + = up). Airborne bodies fall at their world's height_gravity
    // Multiplies both gravities this body feels (the world's plane gravity and its height gravity): 1 = normal, 0 = none
    // (a balloon or a straight-flying dart), 0.5 = floaty, negative = pulled the other way. Set to 1 by every creation path.
    float gravity_scale;

    // ============================================================================
    // WARM FIELDS - Bounds, Rotation, Collision (~96 bytes)
    // ============================================================================
    Vector2d bounds_origin;    // Derived parent-space AABB minimum for box, grid, and hit-test helpers
    Vector2d bounds_size;      // AABB width/height
    Vector2d local_geometry_center; // Cached center of the local vertex bounds
    Vector2d local_axis_x;     // Object's Forward/Right axis (cos(rotation), sin(rotation))
    Vector2d local_axis_y;     // Object's Up axis
    float rotation;            // Rotation angle in radians
    float angular_velocity;    // Rotational velocity (radians/sec)
    float angular_acceleration; // Rotational acceleration (radians/sec²)
    float torque;              // Angular force accumulator
    float inertia;             // Resistance to rotational acceleration
    float inverse_inertia;     // 1.0f / inertia (0.0f if rotationally static)
    float radius;              // Bounding circle radius

    // ============================================================================
    // COLD FIELDS - Metadata, Rendering, Hierarchy (~variable size)
    // ============================================================================
    Surface2d surface;       // Vertex data (heap-allocated LArray inside): the LOOK. Collision uses `collider`
    Collider2d collider;     // Collision PIECES (inline, copyable by value). Fitted from the outline until edited
    Vector2d parent_offset;   // Relative to parent (only used for child entities)
    ColourRgba line_colour;  // Outline color
    ColourRgba fill_colour;  // Fill color
    float line_width;        // Outline width in screen pixels (OUTLINE_DEFAULT_LINE_WIDTH; 0 = no outline)
    float emissive;          // Brightness the body gives off whatever the light (0 = lit as usual; 1 = its own colours;
                             // up to BODY2D_MAX_EMISSIVE, brighter, which bloom spreads). See DrawEntityBody.
    ShapeType shape_type;    // Shape classification for collision algorithms
    int edge_count;          // Cached edge count
    EntityRoleFlags roles;                         // Semantic roles assigned to this entity
    EntityRoleFlags collision_role_mask;           // Roles this entity may collide with
    EntityCapabilityFlags capabilities;          // Persistent gameplay behaviours this entity supports
    EntityConstraintFlags constraints;           // Physics restrictions on this entity
    EntityStatusFlags status_flags;              // Runtime status such as alive or sleeping
    EntityId id;             // Universal entity ID
    EntityId parent_id;      // Parent entity ID (INVALID_ENTITY_ID if root)
} Body2d;

typedef struct Body2dParams
{
    Vector2d anchor_position;
    Vector2d velocity;
    Vector2d acceleration;
    Vector2d momentum;
    float mass;
    float restitution;
    float friction;
    float radius;
    float width;
    float height;
    PolygonShape hitbox; // Authored local-space polygon (count 0 = none). Inline, so params stay copyable by value
    // Authored collider pieces (see Body2d.collider). Applied only when has_collider is set; otherwise the pieces
    // are fitted from the outline.
    bool has_collider;
    Collider2d collider;
    int vertice_count;
    // Gravity scale (see Body2d.gravity_scale). Applied only when has_gravity_scale is set, so zero-initialised
    // params keep the default of 1.
    bool has_gravity_scale;
    float gravity_scale;
    // Outline width in pixels (see Body2d.line_width). Applied only when has_line_width is set, like gravity_scale.
    bool has_line_width;
    float line_width;
    // Emissive brightness (see Body2d.emissive). Applied only when has_emissive is set.
    bool has_emissive;
    float emissive;
    ShapeType shape_type;
    ColourRgba line_colour;
    ColourRgba fill_colour;
    Surface2d surface;
} Body2dParams;

typedef struct Body2dPrimitiveParams
{
    Vector2d dimensions; // Rectangle uses width/height; triangle and arrow use length/width
    float radius;        // Circumradius used by the equilateral triangle
    float head_length;   // Optional arrow head length; zero selects the default proportion
    const PolygonShape *polygon; // SHAPE_POLYGON only: borrowed authored vertices, read during creation and never stored
    ColourRgba colour;
} Body2dPrimitiveParams;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

// Apply roles, collision role mask, capabilities, constraints, status, and render colours.
void Body2d_ConfigureMetadata(Body2d *object, EntityRoleFlags roles,
                                 EntityRoleFlags collision_role_mask,
                                 EntityCapabilityFlags capabilities,
                                 EntityConstraintFlags constraints,
                                 EntityStatusFlags status_flags,
                                 ColourRgba line_colour, ColourRgba fill_colour);
// Align an opted-in entity's rendered geometry with its current velocity vector.
void Body2d_SyncOrientationToVelocity(Body2d *object);
// Configure an entity's normal collision bounce coefficient, clamped to [0, 1].
void Body2d_ConfigureRestitution(Body2d *object, float restitution);
// Configure an entity's tangential collision friction coefficient, clamped to zero or greater.
void Body2d_ConfigureFriction(Body2d *object, float friction);
Body2d Body2d_Make(float mass, Vector2d anchor_position, Vector2d velocity, Vector2d acceleration, Surface2d surface);
// Create an allocated Body2d directly, transferring surface ownership on success.
Body2d *Body2d_Create(float mass, Vector2d anchor_position, Vector2d velocity, Vector2d acceleration, Surface2d surface);
Body2d Body2d_MakeSymmetric(int vertice_count, float radius, ColourRgba colour, float mass, Vector2d anchor_position, Vector2d velocity, Vector2d acceleration);
Body2d Body2d_MakeIrregular(int vertice_count, float min_radius, float max_radius, ColourRgba colour, float mass, Vector2d anchor_position, Vector2d velocity, Vector2d acceleration);
// Create a coloured Body2d from one of the reusable primitive entity shapes.
Body2d Body2d_MakePrimitive(ShapeType shape_type, Body2dPrimitiveParams primitive_params,
                                         float mass, Vector2d anchor_position, Vector2d velocity, Vector2d acceleration);
void Body2d_RebuildGeometry(Body2d *object);
void Body2d_SyncRotation(Body2d *object);

// Clamp an outline width into [0, OUTLINE_MAX_LINE_WIDTH]; a non-finite value gives the default.
float Body2d_ClampLineWidth(float line_width);
// Emissive brightness (Body2d.emissive): 0 (off, the default) up to this (twice its own colours).
#define BODY2D_MAX_EMISSIVE 2.0f
// Clamp an emissive brightness into [0, BODY2D_MAX_EMISSIVE]; a non-finite value gives 0 (off).
float Body2d_ClampEmissive(float emissive);
Vector2d Body2d_VelocityAtPoint(const Body2d *body, Vector2d radius);
// Advance one step. height_gravity is the body's world's height gravity (before the body's own gravity_scale).
void Body2d_Integrate(Body2d *object, float deltaTime, float height_gravity);
void Body2d_RefreshMassProperties(Body2d *object);
float Body2d_MomentOfInertia(float mass, LArray *surface_vectors);
void Body2d_TransformVertices(const Body2d *object, Vector2d *out_world_vertices, int max_vertices);
// Refreshes bounds_origin/size and returns that box: the union of the outline and the collider pieces, at the pose.
Matrix2x2 Body2d_UpdateBounds(Body2d *object, Vector2d out_world_vertices[MAX_SHAPE_VERTICES]);
// World AABB (min in col1, max in col2) of the outline and every collider piece at the entity's current pose,
// anchor and rotation (the same box Body2d_UpdateBounds stores). Pieces within rounding of the outline add nothing.
Matrix2x2 Body2d_WorldExtent(const Body2d *object);
// The integer-cell box (CalcSnappedAABB_Vertices) covering Body2d_WorldExtent: what the spatial map registers.
Matrix2x2 Body2d_SnappedWorldExtent(const Body2d *object);
// Round an already computed world box outward to whole cells (for callers that hold the extent from Body2d_UpdateBounds).
Matrix2x2 Body2d_SnapExtent(Matrix2x2 world_extent);
// Assemble a derived coordinate frame for an object from its existing pose fields, so a
// Body2d can be viewed as a first-class Frame2d uniformly with a Space2d. The frame is a
// read-only VIEW (nothing is cached on the object): the loose pose fields remain the single
// source of truth and the frame is recomputed on each call. A NULL object yields a zeroed frame
// with an identity basis so transform helpers stay well-defined.
Frame2d Body2d_GetFrame(const Body2d *object);
void Body2d_Sleep(Body2d *entity);
// Loud wake: clears SLEEPING and flags the body as woken so the wake can propagate to what rests on it.
void Body2d_Wake(Body2d *entity);
// Quiet wake: clears SLEEPING only. For bodies that need to become dynamic but release nothing above them.
void Body2d_WakeQuiet(Body2d *entity);
// Sleep-onset hold: clamp an awake body's sleep timer just short of sleeping (one step of slack at dt).
void Body2d_HoldSleep(Body2d *entity, float dt);


#endif
