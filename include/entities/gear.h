#ifndef GEAR_ENTITY_H
#define GEAR_ENTITY_H

#include "entities/entity_id.h"
#include "physics/body2d.h"

/**********************************************************************************************
 *
 * GEAR COMPONENT
 *
 * Game-logic state for gear entities. A gear is a toothed rotating body that MESHES with
 * neighbouring gears and propagates rotation through the resulting gear train at a ratio
 * set by the engaged gears' tooth counts. Continuous rotation itself is stored in the base
 * body's Body2d.angular_velocity; this component holds the meshing/ratio state that
 * GearSystem_Update reads to detect engagement and synchronise driven gears. A gear does not turn by itself: its DRIVER
 * is a gear that carries a MOTOR (MotorComponent, max_torque > 0), and the gears meshed to it follow at the tooth ratio.
 * Torque-sharing gear trains (a load back-driving the motor, or several motors on one train) are not modelled: driven
 * gears are coupled kinematically to their driver, and a second motor in the same train follows the first.
 *
 * NOTE: tooth_count is the MESHING tooth count (gear-ratio maths), which is distinct from
 * the base body's vertice_count (the number of visual facets CreateVertices_Gear draws).
 *
 **********************************************************************************************/

// Maximum number of simultaneous mesh partners tracked per gear. A fixed cap keeps the
// component representable in packed component stores (no per-gear allocation). A planetary
// hub rarely engages more than a handful of neighbours; raise if a use case needs more.
#define GEAR_MAX_MESH_PARTNERS 6

// Component data for gear entities: authored meshing identity + runtime engagement state.
typedef struct GearComponent
{
    // --- Authored meshing identity (seeded from GearComponentParams) ---
    int tooth_count;              // Number of meshing teeth; drives gear ratios (ratio = t_a / t_b).
    float module;                 // Gear module (tooth pitch). Two gears mesh only when modules match.

    // --- Derived cache ---
    float pitch_radius;           // module * tooth_count / 2. Centre distance for meshing detection.

    // --- Runtime engagement state (maintained by GearSystem_Update) ---
    int rotation_sign;            // +1 / -1 handedness propagated along the train (meshed externals oppose).
    int mesh_partner_count;       // Number of valid entries in mesh_partners.
    EntityId mesh_partners[GEAR_MAX_MESH_PARTNERS]; // Currently engaged neighbour gears.

    // --- Resolved physics-flag policy (opt-in; copied from GearComponentParams) ---
    // Held on the component so the attach/detach lifecycle hooks read a single resolved
    // source rather than re-deriving. The create/parse path defaults these to historic
    // behaviour (lock_position=true); the attach path may opt out.
    bool lock_position;           // true: attach locks the body in place (PINNED).
} GearComponent;

// Configurable gear component values supplied by a prefab or caller. Only the authored
// meshing identity is specified here; all runtime engagement state is derived at creation
// (pitch_radius) or maintained by the gear system (partners, sign).
typedef struct GearComponentParams
{
    int tooth_count;              // Meshing teeth; must be > 0.
    float module;                 // Gear module (tooth pitch); must be > 0.

    // --- Opt-in physics-flag policy (default to historic behaviour on the create path) ---
    // The create/parse path must set lock_position=true explicitly (C zero-initialises omitted
    // fields to false), preserving today's locked gear.
    bool lock_position;           // true: attaching the gear locks the body's position.
} GearComponentParams;

// Create an allocated gear entity from the supplied creation parameters.
Body2d *GearEntity_Create(const Body2dParams *params);

// Initialise runtime gear component state from prefab-configurable values. Returns false on
// invalid params (non-positive tooth_count or module). Mirrors PortalComponent_Initialise.
bool GearComponent_Initialise(GearComponent *component, const GearComponentParams *params);

#endif
