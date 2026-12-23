#ifndef MATTER_COMPONENT_H
#define MATTER_COMPONENT_H
#include <stdbool.h>
#include <stdint.h>              // uint32_t (break_count)
#include "physics/matter_grid.h" // MatterGridId
#include "entities/substance.h"  // Substance
// Matter component: makes a 3D body a MATTER body. Its cells (a MatterGrid, physics/matter_grid.h) are the single
// source of truth for the body: the body's pieces (collider), mass, centre of mass and inertia are always derived from
// them (world/matter_body.h), and the Substance decides the density and how the matter breaks. A body without this
// component is an ordinary PIECES body; the component's presence is the only flag.
//
// A BODY component (EntityComponent_AppliesTo), refused while the body has a MeshComponent (and the mesh while it has
// this). A flat POD holding only the registry handle of its grid (no heap), so it is memcpy-safe like the others; the
// grid is owned by this component alone and freed by the grid store's collection once no component holds it.
typedef struct MatterComponent
{
    MatterGridId grid;   // The body's cells
    Substance substance; // What the matter is made of
    // Breaks the body has had. It seeds the next break's randomness (with the cell count), and it is saved with the
    // body (so in undo steps too): undo a break and repeat it, and it breaks the same way.
    uint32_t break_count;
} MatterComponent;
// Whether the component names a grid that exists and holds a valid substance.
bool MatterComponent_IsValid(const MatterComponent *component);
#endif
