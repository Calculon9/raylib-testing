# Unified collider plan

Status: proposal (revision 2, after an independent design review: `.agents/reviews/unified-collider-plan-review.md`,
7 high, 8 medium, 3 low). Nothing is built. "Not verified" marks code that was not read in full.

## Goal

A body's collider is one explicit list of pieces, each with a kind and a role, the same idea in 2D and 3D, so that a body
can mix matter cells with ordinary pieces (a 3D feature first) and nothing asks "is this a matter body?".

## What exists

- A 3D body has up to 8 inline `Body3dPiece` (box, sphere, hull, convex). A 2D body has up to 16 `Piece2d` (box, circle,
  polygon) in `Collider2d`, documented as mirroring the 3D pieces. Both are copied by value. The COLLIDER card, the
  collider view and the piece limits are already shared; the data types are not.
- Matter is a body-level component (`MatterComponent`: grid id, palette, break count). Its collider is DERIVED: rebuild
  (`RemakeFromCells`) overwrites the pieces with one CONVEX hull piece (`MatterGrid_HullPiece`) and collision uses the
  grid's chunk boxes (`CellsOf`, `CollideMatterPair`).
- About 73 `EntityRegistry_GetMatter` call sites ask "is this matter?"; about 30 hold real logic.

## Design (revised)

Unified means one vocabulary and one query interface over 2D and 3D, not one struct.

1. **The matter piece is the existing derived hull piece, marked.** Add a role flag to `Body3dPiece` (for example
   `role = PIECE_ROLE_MATTER`) and keep its shape CONVEX with its own convex id. Do NOT add a payload-free kind that is
   resolved through the registry: `Body3d_PiecePose` is in the `physics` layer (a leaf with no registry access), and
   `Body3d_PieceRadius`, `Body3d_PieceContains`, `Body3d_PieceFootprint`, `Body3d_BoundingRadius` take a bare piece with no
   body or id. A flagged hull keeps all of them, and the roughly 146 `BODY3D_SHAPE_*` sites, working unchanged.
2. **Hull lifetime stays as it is.** `World3d_CollectConvexSolids` marks the solids of CONVEX pieces, so a flagged hull
   in the array is marked automatically. The cache must not move into the grid (its id would dangle).
3. **The marker means "derived: do not save, do not edit, rebuild owns it".** `RemakeFromCells` rewrites only the flagged
   piece and leaves other pieces alone; a matter body without other pieces behaves and saves exactly as today.
4. **One matter piece per body**, referring to the body's component by being on that body. 2D gets the same flag on `Piece2d`
   (its hull points live in the shared `Collider2d.points` pool; a flagged piece must be skipped by `Collider2d_Refit` and
   `FitToOutline`).
5. **Rigid-piece substance (decision 2, now settled by the registry).** SUBSTANCE is `EXCLUDED_BY` MATTER, and mass comes from
   `matter->palette`, so a body-level Substance override cannot exist on a matter body. Recommended: a rigid piece names one
   material of the body's palette by index (1 byte), so density, grip and bounce come from the palette with no new data.
   Alternatives: a field per piece (32 bytes by 8 on every body), or lifting the exclusion.
6. **Collision of a mixed body** (phase 5) is specified per body kind below, before any code.

## Phase 0: baselines (do first)

The bench prints timings that vary and the scripts have no baseline compare. Before phase 3, save the Debug and Release
bench and frame-test output to `build/baseline/`. Define "identical" as: every `check:` line ok, the deterministic counts
(contacts, boxes, bodies asleep) equal, timings within an agreed percentage.

## Phases

"Format" marks a scene-format change (needs your approval). Checks per `.kiro/steering/verification.md`: Debug build,
tests, Debug and Release bench, frame test, a scene load and re-save.

| # | Phase | Behaviour change | Format | Size |
|---|---|---|---|---|
| 1 | Collider query facade | none | no | medium |
| 2 | Palette into the grid (optional) | none | no (memory only) | medium |
| 3a | Piece role flag; hull flagged; collector test | none | no | small |
| 3b | `RemakeFromCells` keeps other pieces; incremental path tests the flag | none for pure matter | no | medium |
| 4 | 2D flag on `Piece2d` (no mixed 2D collision) | none | no | small |
| 5 | Mixed collision, 3D only | new capability | no | large |
| 6a | Mass, centre shift, rigid-piece offsets | new capability | no | medium |
| 6b | Break rule and debris | new capability | no | large |
| 6c | Saving mixed bodies | new capability | YES | medium |
| 7 | UI | new capability | no | medium |

### 1. Matter queries (done)

Built smaller than first planned: two general helpers in the matter module (`entities/matter.h`), not a new module. `Matter_IsMatter(id)` answers "are this entity's outline, pieces and mass derived from cells?" and `Matter_GridOf(id)` is the one place that turns an entity into its grid. They replaced the private `IsMatterBody` and about 20 repeated lookups (editors, collider fields, info strip, state manager, stats, 2D and 3D collide, renderers, both body codecs). Sites that need the component itself (palette, mesh draw) still read it. A richer per-piece query (kind, role, source) is added in phase 3, when the role flag exists to answer it. Exit met: `EntityRegistry_GetMatter` remains only in matter code, the fluid system, the scene component codec, the registry and three renderer sites that need the palette.

### 2. Palette into the grid (optional)

Resizes `MatterComponent` (672 bytes asserted in `scene_component_codec.c`) and moves what `Matter_MassProperties` reads.
Do it after decision 2; skip it if rigid pieces name a palette index as recommended (the palette can stay where it is).

### 3. Piece role in 3D

Status: 3a done (`Body3dPiece.role`, set by `MatterGrid_HullPiece`, carried by `PreparePiece`; bench `piece role check`). 3b done (`RemakeFromCells` keeps the body's own pieces and rewrites only the marked hull; the incremental test uses the marker; bench `piece role check` covers a body's own box surviving both rebuild paths). Phase 3 is complete.

3a: the role flag, `RemakeFromCells` sets it on the hull. Add a test that forces a convex collect between a break and a step
(the hull must survive). 3b: rebuild keeps unflagged pieces; the incremental path (`piece_count == 1 && pieces[0]` is CONVEX,
`matter_body3d.c:34`) tests the flag and index instead; `Body3d_ParamsOf`, `MatterBody3d_Convert` (`Body3d_LocalBounds` over
all pieces) and `BodyContains` (`Body3d_PieceContains`) are checked for pieces they would now see.
Exit: bench and frame test equal to the phase 0 baseline; the user's matter scene loads and re-saves byte-identical;
copy and paste and `World_MoveBody` (2D to 3D) of a matter entity checked (not verified today).

### 4. Role flag in 2D

Status: done. One `PieceRole` enum (`collider_limits.h`) serves `Body3dPiece` and `Piece2d`; `MatterBody2d_HullCollider` marks its piece and a baked fallback hull is made ordinary. `Collider2d_Refit` needs no new skip: a derived collider is built through `Collider2d_SetPieces`, so it is custom and never follows the outline (the bench `2D piece role check` pins this). `Collider2d_Scaled` already copies the piece, so it keeps the role.

Flag on `Piece2d`, set by `matter_body2d.c` rebuild; `Collider2d_Refit` and `FitToOutline` skip it. Phases 5 and 6 are 3D only:
2D can hold the flag but has no mixed collision or break (`HullCollider`, `SetBakedPieces`, `CheckCellCollision2d` stay as they are).

### 5. Mixed collision (3D)

Status: done for the pair, floor and wall planes, the ray cast and the renderer (bench `composite check`). `ReduceContacts` and `MATTER_CONTACT_LIMIT` moved into `world3d_collide.c`; `CollidePair` and `CollideStatic` cut the cell contacts themselves, so a body's own pieces keep theirs (the rigid pieces' contacts with footprint walls and the volume still share the cap with the hull). Also shared: `IsDerivedHull`. `BodyReach` needed no change (`Body3d_BoundingRadius` covers every piece). Not changed: seams (matter bodies stay excluded), sun shadows (not verified for a composite).

A table is written first (rows: body kinds; columns: pair, static floor and walls, blocks, the world volume, ray cast,
sensors and portals):
- `CollidePair` and `CollideStatic` run the cell path and the piece path for the same body; a body's pieces never collide with
  its own cells; `CollidePlaneOf` also tests real pieces against floor and walls.
- `BodyReach` (`world3d_collide.c:855`) gains a term for a rigid piece outside the grid box, or the broad phase skips it.
- Ray cast (`world3d_raycast.c:205-241`) keeps a piece hit when the cells miss; the renderer's `replaced` flag
  (`world_renderer3d.c:1424`) draws real pieces; sun shadow includes them; seams (`world3d_seams.c:44`) keep excluding
  bodies with cells (stated, not changed).
- Contact keys: piece-versus-cell contacts use `PieceBits`, cell contacts `CellPairBits` (10 bits, collisions allowed);
  a test shows a piece resting on a cell box does not share a warm start with a cell-on-cell contact.
- `MATTER_CONTACT_LIMIT` (4) is split per piece pair; state its effect on `RecycleResting`.
- Sleeping: a test changes a rigid piece offset on a sleeping mixed body and expects it to wake and re-detect.
Exit: new `matter_bench.c` checks (mixed rest and sleep; piece against another body; piece against floor), and the baseline
numbers for pure matter unchanged.

### 6. Mass, break, save (3D)

Status: 6a done (`Body3dPiece.material`, `Body3dMass`, `Body3d_PieceMass`, `Body3dMass_Add`; `RemakeFromCells` adds the body's own pieces to the cells' mass; the Matter card's REMOVE remaps the pieces' materials as it does the cells'; bench `composite mass check`). 6b done in its simplest form: the body's own pieces stay with the parent body (the island that keeps the body), as the break already works; debris bodies have none; a break that takes every cell leaves an ordinary body of the own pieces (`MatterBody3d_KeepOwnPieces`), else the body is removed as before; a body with pieces of its own is not a fluid container (`FluidSystem_UpdateWorld3d`). The touch-most-island rule is not built (change it later if needed). Bench `composite break check` covers the keep-own-pieces step directly (the bench host has no world entity, so it cannot go through `RemoveInRadius`). 6c done: a body with matter writes `"pieces":[{"shape":"matter"}, its own pieces...]` (an own piece may carry `"material"`), never the derived hull or any shape keys; the loader adds a marked placeholder hull and a zero mass centre, and refuses a record whose matter entry and matter component do not match. Scenes saved before this (matter bodies with no shape) no longer load, by agreement; `tools/make_plant_scene.ps1` and the matter body prefab were updated, and the script's truncated last line was repaired. Verified by loading and re-saving a hand-edited scene with a rigid piece on the Reactor.

- 6a: mass, centre and inertia summed per piece (cells plus each piece's mass, offset, own inertia, parallel-axis term).
  Rigid-piece offsets are re-measured from the new centre whenever cells go (`Body3d_CentreShift` over all pieces).
- 6b: break rule. A rigid piece stays with the island it touches or overlaps most, in the grid's frame; equal overlap goes to
  the lower island number (deterministic); an island touching none becomes debris; particles cannot carry a piece. New
  `MatterBreakSink` field, used by `SplitRegions` and `SettleByFloods`; `max_debris` unchanged. Hits and blasts
  (`matter_system.c`, 8 sites, not verified) test the piece or the cell struck. Fluid containers refuse mixed bodies with a
  logged reason.
- 6c: save. A matter body writes its unflagged pieces beside `matter`; the flagged hull is never saved. Needs a load order
  (the placeholder-box path, pieces in the body frame before the centre shift), a `scene_migrations.c` rule (not read), and
  a statement of what an older build does with a new file. Old files load as before.
Exit: bench checks (mass, break with a rigid piece, save round trip), frame test, user's scene unchanged on load and re-save.

### 7. UI

Status: done. The COLLIDER card edits a matter body's own pieces (size, offset, rotation, shape, corners, add, remove) and refuses only the derived hull (`Body3d_PieceIsDerived`); a Material dropdown (the shared `SmPicker` picker) names the palette material the chosen own piece weighs as; the source line reads "Matter + own pieces"; every reshape of a matter body goes through `MatterBody3d_Reshape` (the bench's `AddOwnPiece` uses it too). A body is made a composite by converting it to matter (COMP) and adding pieces. Not done: a Material entry with a name other than its number and preset.

The COLLIDER card gets "add matter piece"; a per-piece material (palette index) field; the Matter card edits the cells.

## Decisions needed from you

1. Rigid-piece substance: palette index (recommended), a field per piece, or lift the exclusion?
2. Phase 2 (palette into the grid): skip if decision 1 is the palette index?
3. Break rule above, or an authored attachment?
4. 3D only for mixed bodies (2D keeps only the flag), as now planned?
5. Phase 6c file format shape (unflagged pieces beside `matter`)?

## Out of scope

Welding separate bodies (no two-body constraint exists); several matter pieces in one body; mixed bodies in 2D; any
format change before 6c.

## Risks

- Silent breaks in systems that assume one body is one grid: fluids (interior found by flooding the grid), hit gating,
  seams, the renderer. The world volume is a separate grid (not a body) and is unaffected.
- Test coverage: the headless tests link `world3d_matter_stubs.c`, which stubs `GetMatter` to NULL, so only
  `matter_bench.c` (inside the game exe) exercises matter. New checks must be named and added per phase, and the stubs
  updated for any changed `body3d` API.
- `Body3d` and `Collider2d` are copied by value; nothing in a piece may own memory (the flag and a convex id are fine).

## Related cleanups (not part of this plan)

A layering note in `docs/`; moving the texture and mesh registries below `entities`; routing save/load dialogs through a
callback; finishing the split of `state_manager_system.c`.
