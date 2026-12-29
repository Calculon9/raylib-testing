/**********************************************************************************************
*
CIRCLOID MODULE
*
**********************************************************************************************/
#ifndef COORDINATE_SPACE_H
#define COORDINATE_SPACE_H
#include "common/common.h"
#include "math/cvectors2d.h"
#include "math/affine_space_ops.h"
#include "physics/body2d.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// MAX_CELL_OCCUPANCY lives in world/cell_occupancy.h; include that header directly (world/world.h does).

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

typedef enum CellFlags
{
    CELL_FLAG_NONE = 0,
    CELL_FLAG_SOLID = 1 << 0,
    CELL_FLAG_WALKABLE = 1 << 1,
    CELL_FLAG_HAZARDOUS = 1 << 2,
    CELL_FLAG_SPAWNABLE = 1 << 3,
    CELL_FLAG_PRESENT = 1 << 4,   // Cell is "really there" (occupied slot). Cleared = absent / carved out.
} CellFlags;

typedef enum CellEffectFlags
{
    CELL_EFFECT_FLAG_NONE = 0,
    CELL_EFFECT_FLAG_DAMAGE = 1 << 0,
    CELL_EFFECT_FLAG_HEAL = 1 << 1,
    CELL_EFFECT_FLAG_PUSH = 1 << 2,
    CELL_EFFECT_FLAG_SLOW = 1 << 3,
} CellEffectFlags;

typedef struct CellEffect
{
    CellEffectFlags type_flags;
    float magnitude;
    float duration;
} CellEffect;

typedef CellFlags CellFlag;
typedef CellEffectFlags CellEffectFlag;

typedef enum FrameGeometryType
{
    GRID_GEOMETRY_REGULAR,
    GRID_GEOMETRY_SHEARED_Y,
    GRID_GEOMETRY_SHEARED_X,
    GRID_GEOMETRY_ISOMETRIC,
    GRID_GEOMETRY_PERSPECTIVE,
    GRID_GEOMETRY_RADIAL
} FrameGeometryType;

typedef struct CoordinateSpacePreset
{
    FrameGeometryType geometry;
    Vector2d resolution;
    Basis2d basis;
} CoordinateSpacePreset;

#define COORDINATE_SPACE_DEFAULT_RESOLUTION ((Vector2d){5.0f, 4.0f})

typedef struct Cell
{
    CellFlags flags;     // Static tile identity and interaction rules.
    CellEffect effect;   // Behaviour applied by this cell to overlapping entities.
    float value;         // Scalar field value for generic cell data.
    Basis2d warp_basis;  // Local basis that warps the MOTION of an entity occupying this cell; identity = inert. Kept separate from flags/effect.
    int tile_type;       // Authored tile identity; index into the shared tile palette. 0 = default (the cell uses the grid's own colour_fill). Plain value, no heap ownership — the Cell stays memcpy-safe.
} Cell;
// Locks in the dense-storage saving: per-cell entity lists live in World2d.cell_occupancy and derived origins are
// computed on demand, so a Cell is exactly 40 bytes. If Vector2d/Basis2d change size this fails the build.
_Static_assert(sizeof(Cell) == 40, "Cell must stay 40 bytes: keep occupancy and derived origins out of the dense array");

// Lightweight coordinate-space geometry used by UI panels without a cell grid.
typedef struct UISpace2d
{
    Frame2d frame;
    int rows;
    int columns;
} UISpace2d;

// A bare-bones coordinate space with no associated object or physicality. Use for describing a logical child grid space.
// bounds_origin is this child space origin in its own local frame. Parent-space placement is stored externally
// (for example, a world center in universe space) and mapped via transform helpers.
// THE SIMULATION DATA CONTAINER (used by world.h, where each world owns one)
// This is the domain object that represents your physical game worlds.
typedef struct Space2d {
    Frame2d frame;       // Math representation! Brings basis, tracking, and boundaries
    int rows;
    int columns;
    DArray cells;               // The grid data buffer (linear form)
    float unitArea;
    Vector2d grid_origin;       // Local coord that maps to cell (0,0); lets a frame be centered on a finite grid.
    unsigned int revision;      // Counts changes of the cells' presence, flags or tiles (Space_NoteCellsChanged), so
                                // what is built from them (a 3D world's volume) knows to follow
} Space2d;

// THE VISUAL MANAGER LAYER
typedef struct GridSpace2d {
    Space2d space;
    ColourRgba colour_fill;
    ColourRgba colour_line;
    Body2d object;
} GridSpace2d;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_REGULAR;
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_SHEARED_Y;
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_SHEARED_X;
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_ISOMETRIC;
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_PERSPECTIVE;
extern const CoordinateSpacePreset COORDINATE_SPACE_PRESET_RADIAL;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
GridSpace2d NewGridSpace2d_FromPreset(Vector2d origin_in_parent, CoordinateSpacePreset preset, ColourRgba colour_fill, ColourRgba colour_line);
GridSpace2d NewGridSpace2d(Vector2d origin_in_parent, Vector2d local_resolution, Basis2d basis, ColourRgba colour_fill, ColourRgba colour_line);
// Create UI coordinate-space geometry without allocating grid cells.
UISpace2d NewUISpace2d(Vector2d origin_in_parent, Vector2d local_resolution, Basis2d basis);
Space2d NewSpace2d(Vector2d origin_in_parent, Vector2d local_resolution, Basis2d basis);
void RebuildSpaceCells(Space2d *space);
struct GridGrowthPlan; // Forward declaration; full type in world/world_growth.h.
// The ONE place that lists authored cell state (flags, tile_type, warp_basis, effect, value). Excludes
// per-cell entity occupancy (transient; lives in World2d.cell_occupancy) (derived origins come from Space_CellLocalOrigin).
void Cell_CopyAuthored(Cell *dst, const Cell *src);

// Cell flag / cell effect names for saves. ToNames writes the name of each bit set into out_names (at most capacity)
// and returns the count (static strings); FromName looks up one lower-case name and returns false when unknown.
size_t CellFlags_ToNames(CellFlags flags, const char **out_names, size_t capacity);
bool CellFlag_FromName(const char *lower_name, CellFlags *out_bit);
size_t CellEffectFlags_ToNames(CellEffectFlags flags, const char **out_names, size_t capacity);
bool CellEffectFlag_FromName(const char *lower_name, CellEffectFlags *out_bit);
// Local-space origin of a cell (grid_origin + column*u + row*v), derived on demand since Cell no longer stores it.
Vector2d Space_CellLocalOrigin(const Space2d *space, int cell_index);
// Lattice helpers: ABSOLUTE local-space cell coordinates, stable under growth (see world/world_growth.h).
bool Space_LatticeFromLocal(const Space2d *space, Vector2d local, int *out_lx, int *out_ly);
int Space_IndexFromLattice(const Space2d *space, int lx, int ly); // -1 if outside the grid.
Cell *Space_GetCellAtLattice(Space2d *space, int lx, int ly);      // NULL if outside the grid.
// Apply a growth plan: allocate non-fatally, copy, commit, free the old buffer.
// Returns false and changes NOTHING on allocation failure or plan mismatch. Drain-time only.
bool Space_GrowCells(Space2d *space, const struct GridGrowthPlan *plan);
// Apply any resize plan (growth or trim, shifts may be negative) through the same validate -> allocate -> copy ->
// commit -> recompute -> free sequence. Old cells outside the new grid are dropped. Same failure contract.
bool Space_ResizeCells(Space2d *space, const struct GridGrowthPlan *plan);
Cell *GetCellFromCoords(Space2d *space, Vector2d local_coords);
int GetIndexFromCoords(Space2d *space, Vector2d local_coords);
// Return whether the cell at cell_index is PRESENT (really there). NULL space / NULL buffer /
// out-of-range index all read as absent (returns false).
bool Cell_IsPresent(const Space2d *space, int cell_index);

// Return whether a space-local point lies inside a PRESENT cell. Points outside the grid, or
// inside a cell whose PRESENT flag is clear, return false. NULL space returns false.
bool Space_IsPointInPresentCell(const Space2d *space, Vector2d point);
// Mark the cell at cell_index present/absent by toggling CELL_FLAG_PRESENT in place. An
// out-of-range index is a no-op. Returns whether the stored presence bit actually changed.
// Never reallocates, resizes, or changes cells.count.
bool Space_SetCellPresent(Space2d *space, int cell_index, bool present);
// Record that a cell's presence, flags or tile has changed (anything that edits a cell directly calls this; resizing the
// grid does too). NULL-safe.
static inline void Space_NoteCellsChanged(Space2d *space)
{
    if (space)
    {
        space->revision++;
    }
}
void CalcSnappedAABB_Vertices(Vector2d *object_surface_vertices, int object_surface_vertices_count, Vector2d object_offset, Vector2d out_vertices[4]); // Returns the 4 corners of the integer cell rectangle (in absolute world-local units) covering the object's world-local AABB
Frame2d CreateFrame2d(Basis2d basis, Vector2d origin_in_parent, Vector2d local_resolution);

#endif

