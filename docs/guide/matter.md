# Matter Bodies

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**Matter bodies** (`entities/matter.h`, `entities/substance.h`, `physics/matter_grid.h`, `world/matter_body3d.h`, `world/matter_debris.h`, `system/entities/matter_system.h`). A 3D body has one of two shape sources. A PIECES body is the ordinary one (its pieces are edited directly). A MATTER body carries a MATTER component, and that component's presence is the only flag.

Terminology: a "cell" is still the world's grid cell; the object's units are MATTER CELLS; the "collider" is the body's pieces; "debris" is removed matter in flight; the SUBSTANCE is the matter's physical properties (`MaterialComponent` stays the visual look and is not reused). The component holds a `MatterGridId`

(a handle into a grid store owned by `matter_grid.c`, freed by the same mark-and-sweep collection point as the convex solids) and a `Substance` (density, hardness, brittleness 0..1, cohesion 0..1, melting point; the melting point is stored and editable but nothing reads it yet). The grid is the single source of truth:

`MatterBody3d_Rebuild` derives the body's one piece (the convex hull of the cells' extreme corners in 14 directions), the mass (density times the cells' volume; a mass-0 body stays static) and the centre of mass and inertia (from the cells).

COLLISION BY CELLS: a matter body collides with bodies, the floor and the walls by its cells, through each chunk's cached collision boxes (`MatterGrid_ChunkBoxes`: the chunk's matter greedily merged into boxes, faces inside the matter closed so nothing catches on the seams; rebuilt only for chunks whose cells gained or lost matter), so holes and dents collide as they are drawn.

The hull serves the broad phase (widened to the cells' box), the world's blocks, shadows and ray casts. 2D matter entities do the same in the 2D narrow phase (`world2d_physics.c`: the cell boxes as rectangles). BAKE turns the body into an ordinary one with up to 8 boxes when they make the matter (`MatterGrid_BakePieces`), else the hull. Conversion (COMP MATTER card:

CONVERT / BAKE, `matter_fields.c`) fills cells whose centres lie inside a piece and keeps the mass; cell size changes on the fly by resampling (half-volume rule). 3D bodies and 2D matter entities share the conversion core (`MatterGrid_FromRegion` builds and trims the lattice from a point-in-shape test, `MatterComponent_ForGrid` picks the density that keeps the mass), the debris

direction (`MatterBreak_AwayFrom`) and the finishing of a deferred break (`MatterDebris_FinishFragments`). A 2D body's resampling stays its own (`Resample2d` in `matter_body2d.c`): it applies an exact half-area rule in old-cell units, which rounds half-covered cells differently from the 3D half-volume rule, so sharing it would change saved 2D results. DAMAGE:

`MatterSystem_ReadHits` (straight after `World3d_Update`, while event indices are valid) turns begin touches with a closing speed of at least `MATTER_HIT_MIN_SPEED` (3) into id-based hits; `MatterSystem_UpdateWorld3d` (after the projectiles) applies them within `MATTER_HIT_BUDGET_SECONDS`

(4 ms) a frame, carrying the rest to the next frame, and rebuilds each broken body once at the end. The energy `0.5 m_eff v^2`

(reduced mass for two bodies, the body's own against the static world) over `hardness * cell_size^3` gives N cells' worth (below 1 nothing happens), and the removal radius is `cell_size * cbrt(3N / 4pi) * (1 + MATTER_SHATTER_GAIN * brittleness)`, at most `MATTER_MAX_RADIUS_CELLS` (12) cells, centred half a cell inside the contact. `MatterBody3d_RemoveInRadius`

(the shared entry point, for explosions later too) removes the cells within the radius with an edge roughened deterministically by `MATTER_JAGGEDNESS * brittleness` (a cell-index hash, so a scene replays the same), then one cohesion pass removes surviving cells left hanging by fewer than `floor((1 - cohesion) * 3 + 0.5)` faces.

The survivors are split into 6-connected islands: the largest keeps the entity id; another island of 4 or more cells becomes a new matter body (`World3d_SpawnBody`, with the parent's pose, look, flags without STATIC/PINNED, its velocity at the island's centre, a copy of the substance and of any MATERIAL; no other component); smaller ones become particles.

The removed cells are cut into fragments (`FragmentCells`): a seeded flood fill whose fragment size, in world units, comes from cohesion (larger), brittleness (smaller) and the break's severity (an impact's grows with its speed, a blast's is `MATTER_BLAST_SEVERITY`), fine at the centre and up to `1 + MATTER_FRAGMENT_GROWTH` times larger at the edge, varied by the substance's

`variation`. The seed is the body's `break_count` (saved, so undo replays a break exactly) and its cell count. A fragment of 1 to 3 cells makes one particle per cell, a larger one a debris body; all fly away from the break's centre, bent towards the contact normal, at `MATTER_DEBRIS_KICK` times the impact speed (a blast: its speed).

A break makes at most `MATTER_MAX_DEBRIS_PER_BREAK` (12) debris bodies and emits at most as many particles as the ring holds: fragments are started from randomly drawn cells only until both are spent, and the removed cells never reached are dust, removed without being cut or shown (so a large blast costs little more than a small one past that point).

Whether the survivors split is settled from the cells lining the hole: grouped through each other, then, when there are several groups, flooded outwards together until one part is still growing (a part whose flood runs out is cut off), so the cost follows the parts cut off rather than the body's size.

The rebuild after a break keeps the body's hull when the break spared the 14 cells it was taken from and nothing gained matter (`MatterGrid_HullStillHolds`: no other cell can move it), so only the mass is summed again.

Per world (`World3d.matter`, fixed size): a ring of 256 particles (the oldest overwritten; gravity, a floor bounce, 2.5 s life, faded over the last 30%, drawn as small cubes, no shadows, no wall or block collision) and a ring of 32 debris body ids (the oldest body removed when full). A nudge exempts its body for `MATTER_NUDGE_GRACE` (2 s).

The constants are in `world/matter_body3d.h`. PERSISTENCE: `"matter":{"cell_size","origin","dims","runs","substance"}` in the body's components (`runs` is run-length encoded over the cells, empty first); a body with matter lists it in its `"pieces"` as a `{"shape":"matter"}` entry (no data: the cells are the component's) beside any pieces of its own (each may carry `"material":n`, the palette material whose density it has), and omits shape keys and mass, which are derived on load (the matter entry and the component must go together; a matter body saved before the entry existed no longer loads). The derived hull is never saved.

Neither debris ring is saved: after a load, debris bodies are ordinary matter bodies and particles are gone. Undo is the usual whole-scene snapshot. Limitations: a static matter body is made dynamic through its flags, not its mass; the cell count is capped at `MATTER_MAX_CELLS`

(2097152); the world's blocks, shadows and ray casts see the hull (dents filled); a break with many new bodies costs a frame spike.

Performance of large piles of debris (measurements, diagnosis, industry comparison and a proposed architecture): [../MATTER_PHYSICS_ARCHITECTURE.md](../MATTER_PHYSICS_ARCHITECTURE.md).
