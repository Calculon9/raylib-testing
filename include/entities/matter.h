#ifndef MATTER_COMPONENT_H
#define MATTER_COMPONENT_H
#include <stdbool.h>
#include <stdint.h>              // uint32_t (break_count)
#include "common/common.h"            // ColourRgba (a look's colour)
#include "entities/entity_id.h"       // EntityId (Matter_IsMatter, Matter_GridOf)
#include "physics/matter_grid.h"      // MatterGridId, MATTER_GRID_MAX_MATERIAL
#include "entities/substance.h"       // Substance
#include "resources/texture_registry.h" // TextureId (a look's texture)
// Matter component: makes a 3D body a MATTER body, or a 2D body a MATTER entity. Its cells (a MatterGrid,
// physics/matter_grid.h; one cell deep for a 2D body) are the single source of truth for the object: its pieces
// (collider), mass, centre of mass and inertia, and a 2D body's outline, are always derived from them
// (world/matter_body3d.h, world/matter_body2d.h). Each cell holds a material (1 .. MATTER_MAX_MATERIALS), an entry of the
// component's PALETTE of substances, which decides that cell's density and how it breaks (world/matter_break.h, shared
// by both). An object without this component is an ordinary PIECES object; the component's presence is the only flag.
//
// An OBJECT component (EntityComponent_AppliesTo), refused while a body has a MeshComponent (and the mesh while it has
// this). A flat POD holding only the registry handle of its grid (no heap), so it is memcpy-safe like the others; the
// grid is owned by this component alone and freed by the grid store's collection once no component holds it.

// How a material's cells LOOK (its CELL LOOK; the substance says how they behave). Every exposed face of a cell of this
// material is drawn with it, so a break shows the looks of whatever materials it uncovers.
// - texture_id: one cell's worth of texture, repeated once per cell (INVALID_TEXTURE_ID: plain colour).
// - colour: the colour the texture is tinted with, or the plain colour; alpha 0 means the object's own fill colour.
// - variety: 0 .. MATTER_MAX_VARIETY, how much each cell's brightness differs from its neighbours' (by a hash of the
//   cell), so a block reads as separate cells; 0 = every cell alike.
#define MATTER_MAX_VARIETY 1.0f
// Materials one matter object's palette holds: its cells hold 1 .. this (a grid's cells could hold up to
// MATTER_GRID_MAX_MATERIAL; a matter object uses the first MATTER_MAX_MATERIALS).
#define MATTER_MAX_MATERIALS 15
typedef struct MatterLook
{
    TextureId texture_id;
    ColourRgba colour;
    float variety;
} MatterLook;
// The materials of a matter object: entries[m - 1] is material m's substance and looks[m - 1] its look. At least one
// entry; a cell whose material is past `count` (which a valid grid never holds) reads as material 1.
typedef struct MatterPalette
{
    Substance entries[MATTER_MAX_MATERIALS];
    MatterLook looks[MATTER_MAX_MATERIALS];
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
// A palette of the one substance `substance` (material 1), every look the default (MatterLook_Default).
MatterPalette MatterPalette_Single(Substance substance);
// The substance of `material` (1 .. count; anything else reads as material 1).
const Substance *MatterPalette_Substance(const MatterPalette *palette, int material);
// The look of `material` (1 .. count; anything else reads as material 1).
const MatterLook *MatterPalette_Look(const MatterPalette *palette, int material);
// The default look: no texture, the object's fill colour, no variety (exactly how matter was drawn before looks).
MatterLook MatterLook_Default(void);
// Whether a look's values are usable (a finite variety in range; any texture id and colour are).
bool MatterLook_IsValid(const MatterLook *look);
// Whether the palette has 1 .. MATTER_MAX_MATERIALS entries, each a valid substance.
bool MatterPalette_IsValid(const MatterPalette *palette);
// The mass properties of the grid's cells under `palette`. Chunk by chunk: a UNIFORM chunk adds as one box, a MIXED one
// cell by cell. Sums run in double precision. False for an empty grid or a total mass that is not positive.
bool Matter_MassProperties(const MatterGrid *grid, const MatterPalette *palette, MatterMass *out);
// Whether the component names a grid that exists and holds a valid palette.
bool MatterComponent_IsValid(const MatterComponent *component);
// The component for a body or entity just converted to the cells of grid `id`: one material, `base` (the default
// substance when NULL) with the density that keeps `mass` over the grid's cells (a massless, static object, or a grid with
// no matter, keeps `base`'s density). Shared by the 3D and 2D conversions.
MatterComponent MatterComponent_ForGrid(MatterGridId id, const MatterGrid *grid, float mass, const Substance *base);
// Whether entity `id` is matter: its outline, pieces, corners and mass are derived from its cells, so they are not edited
// by hand (the MATTER card edits them). False for INVALID_ENTITY_ID.
bool Matter_IsMatter(EntityId id);
// Entity `id`'s grid, or NULL when it is not matter. The one place that turns an entity into its cells.
MatterGrid *Matter_GridOf(EntityId id);
#endif
