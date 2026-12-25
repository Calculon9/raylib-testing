#ifndef MATTER_COMPONENT_H
#define MATTER_COMPONENT_H
#include <stdbool.h>
#include <stdint.h>              // uint32_t (break_count)
#include "physics/matter_grid.h" // MatterGridId, MATTER_MAX_MATERIALS
#include "entities/substance.h"  // Substance
// Matter component: makes a 3D body a MATTER body, or a 2D entity a MATTER entity. Its cells (a MatterGrid,
// physics/matter_grid.h; one cell deep for a 2D entity) are the single source of truth for the object: its pieces
// (collider), mass, centre of mass and inertia, and a 2D entity's outline, are always derived from them
// (world/matter_body.h, world/matter_entity.h). Each cell holds a material (1 .. MATTER_MAX_MATERIALS), an entry of the
// component's PALETTE of substances, which decides that cell's density and how it breaks (world/matter_break.h, shared
// by both). An object without this component is an ordinary PIECES object; the component's presence is the only flag.
//
// An OBJECT component (EntityComponent_AppliesTo), refused while a body has a MeshComponent (and the mesh while it has
// this). A flat POD holding only the registry handle of its grid (no heap), so it is memcpy-safe like the others; the
// grid is owned by this component alone and freed by the grid store's collection once no component holds it.

// The substances of a matter object's materials: entries[m - 1] is material m. At least one entry; a cell whose material
// is past `count` (which a valid grid never holds) reads as material 1.
typedef struct MatterPalette
{
    Substance entries[MATTER_MAX_MATERIALS];
    int count; // 1 .. MATTER_MAX_MATERIALS
} MatterPalette;
typedef struct MatterComponent
{
    MatterGridId grid;     // The body's cells
    MatterPalette palette; // What each material is made of (material 1 is the object's first substance)
    // Breaks the body has had. It seeds the next break's randomness (with the cell count), and it is saved with the
    // body (so in undo steps too): undo a break and repeat it, and it breaks the same way.
    uint32_t break_count;
} MatterComponent;
// The mass properties of an object's cells (each cell a cube of its material's density), in the grid's axes (the same
// frame as its origin).
typedef struct MatterMass
{
    float mass;       // Sum of density * cell volume
    float volume;     // Volume of the matter cells
    Vector3d centre;  // Centre of mass
    Basis3d inertia;  // Inertia tensor about the centre of mass (symmetric; columns u, v, w are x, y, z)
} MatterMass;
// A palette of the one substance `substance` (material 1).
MatterPalette MatterPalette_Single(Substance substance);
// The substance of `material` (1 .. count; anything else reads as material 1).
const Substance *MatterPalette_Substance(const MatterPalette *palette, int material);
// Whether the palette has 1 .. MATTER_MAX_MATERIALS entries, each a valid substance.
bool MatterPalette_IsValid(const MatterPalette *palette);
// The mass properties of the grid's cells under `palette`. Chunk by chunk: a UNIFORM chunk adds as one box, a MIXED one
// cell by cell. Sums run in double precision. False for an empty grid or a total mass that is not positive.
bool Matter_MassProperties(const MatterGrid *grid, const MatterPalette *palette, MatterMass *out);
// Whether the component names a grid that exists and holds a valid palette.
bool MatterComponent_IsValid(const MatterComponent *component);
#endif
