# World volume and fluids: investigation and proposed architecture
Written to decide whether a 3D world's cells should become volumetric (stacked cells filling the world, as in voxel
games) and how that supports the planned pressurised reactor whose fluids leak when it breaks. "Found" items were read
from the code in this repository; "Estimated" items are arithmetic from those findings; "Proposed" items are designs,
not changes.
## 1. Summary
- A 3D world's cells are its 2D floor grid today: the floor, the border walls and one layer of blocks 1 unit tall. The
  world height (`World3d.layers`) is a nominal size only; no cells sit above the first layer.
- The engine already has a chunked 3D cell grid: the matter grid (`physics/matter_grid.h`). Its storage, collision,
  drawing, ray casting and saving already fit a world volume. Memory is not the obstacle.
- What does not fit yet: a 2 M cell limit, whole-grid passes in the break and body code, a fixed box that cannot grow,
  and drawing that submits every chunk each frame.
- Proposed: each 3D world owns a static, non-destructible matter grid at one cell per unit, sized columns x rows x
  layers. Today's blocks become its first layer, so existing scenes behave the same. Fluids then live in the same chunk
  layout as per-cell volumes, so spills fill rooms and pour off ledges.
- Size: about two to three times the seams work (`world3d_seams.c`). Most of it connects existing pieces; the physics
  core needs no redesign.
## 2. What a 3D world's cells do today (found)
Physics:
- The floor is the plane z = 0 under the grid, and the grid's edges are four walls of unlimited height.
- A solid cell (its tile has CELL_FLAG_SOLID) or an absent cell is a block 1 unit tall (`World3d_IsBlockCell`,
  `CollideBlock`). Faces between neighbouring blocks are closed, so bodies slide over seams.
- Contacts against blocks are kept between steps while the blocks around a body are unchanged (`StaticWorldKey`).
- `World3d_RayCastStatic` steps through the blocks cell by cell. The play camera, launcher aiming and picking use it.
- The 3D engine reads only a cell's presence, its SOLID flag and its tile (colour or texture).

Drawing: the floor from the present cells (lit, with ground shadows), each solid cell as a block, and the blocks in the sun
shadow's height range.

Shared with 2D worlds: size and extents (columns x rows, the grid origin, bounds), placement and picking, the cell paint
tool and growth by painting, cell selection and the CELL view, the scene's `"cells"` and `"grid"` sections, and the cell
lines the transform tool's CELLS snap uses.
## 3. How it is usually done
| Approach | Used by | What the grid is |
|---|---|---|
| Volumetric (voxel) grid | Minecraft, Teardown, Space Engineers | A 3D grid of cells in chunks, so empty space costs nothing. Blocks stack, fluids fill cells layer by layer. |
| 3D tile grid | Godot's GridMap, builder games | A sparse 3D lattice of placed pieces (floor, wall, ramp), mainly for building. |
| No world grid | Unity and Unreal by default | Free space. Floors, walls and terrain are static meshes and colliders; a grid is only for snapping in the editor. |

This engine sits between the first and last rows: a real grid, one layer deep, with static bodies for everything else.
## 4. The matter grid as a world volume
### Found
- Storage: 16 x 16 x 16 chunks (`MATTER_CHUNK_EDGE`). An EMPTY chunk, or a UNIFORM one (every cell the same material),
  holds no cell memory; a MIXED chunk costs 4 KB (a byte per cell since stage 0; 2 KB at the 4 bits before). The chunk
  records are a full array.
- Caches per chunk, each with a dirty flag: collision boxes (`MatterGrid_ChunkBoxes`, greedy merged, faces inside the
  matter closed), drawing quads (`MatterGrid_UpdateQuads`, greedy meshed, a quad never crosses a chunk) and the hull. An
  edit rebuilds only the chunks it touches and their neighbours.
- Collision looks up only the chunk boxes under a body's piece (`CollidePieceWithCells`).
- Ray casts: `MatterGrid_RayCast`, with its own test (`test_matter_grid_raycast`).
- Saving: run-length encoded cells (`"runs"` in the matter component).
- Materials: a cell holds 0 .. 255 (`MATTER_GRID_MAX_MATERIAL`, since stage 0); a matter object's palette still holds 15
  (`MATTER_MAX_MATERIALS`, `entities/matter.h`), each with a look (texture, colour, variety).

### Estimated
- A 512 x 512 x 64 world is 32 x 32 x 4 = 4,096 chunk records; with their caches about 0.5 MB.
- A level is mostly air with solid ground and walls, so most chunks are EMPTY or UNIFORM. 1,000 MIXED chunks (rough
  terrain, rubble) are about 4 MB at a byte per cell.

### What does not fit yet
1. **Cell limit.** `MATTER_MAX_CELLS` is 2,097,152 (128^3); 512 x 512 x 64 is 16.7 M cells. The limit exists for the
   whole-grid passes below, not for storage.
2. **Whole-grid passes.** These allocate per cell of the grid's whole box, filled or not:
   - island labels and their queue (`MatterGrid_LabelIslands`, `SplitSurvivors`): 8 bytes per cell, about 134 MB for
     the world above;
   - break settling (`SettleByFloods`): 6 bytes per cell;
   - box fitting (`MatterGrid_FitBoxes`): 1 byte per cell;
   - mass, centre of mass, inertia and hull (`MatterBody3d_Rebuild`), which only a moving body needs.
   A non-destructible world volume calls none of them. Breakable terrain would need island checks limited to the box
   around the break.
3. **Growth.** A world grid grows when painted past its edge. A matter grid's box is fixed; it can only be resampled to a
   new cell size (`MatterGrid_Resample`). It needs a resize that keeps the cells, which is cheap in whole chunks (the
   chunk records move, their cell memory does not).
4. **Drawing.** `DrawMatterBody3d` submits every chunk's quads each frame with no culling. A world volume needs its chunks
   culled to the camera's view.
5. **Not a body.** As a body its bounding sphere would cover the world, so every body would pair with it in the broad
   phase. It belongs with the other static surroundings: collided in `CollideStatic`, ray cast in
   `World3d_RayCastStatic`, keyed in `StaticWorldKey`.
## 5. Proposed design
### 5.1 The world volume
- `World3d` owns a matter grid (not a component): one cell per world-local unit, its cell (0, 0, 0) at the grid origin,
  sized columns x rows x layers. Its own limit replaces `MATTER_MAX_CELLS` for it (for example 512 per side, as the 2D
  grid's `MAX_WORLD_GRID_DIMENSION`), and the whole-grid break and body passes are never called on it.
- Materials map to tiles: a cell's material is an index into a per-world table of up to 255 tile types (colour, texture,
  SOLID and WALKABLE). The 2D tile catalogue stays the source of the tile definitions. Hazards are not a cell property
  in 3D worlds: they belong to fluids (section 6).
- Cells take 8 bits (decided, section 8). The matter grid moves to one 8-bit format for every grid, matter bodies
  included, rather than keeping a 4-bit and an 8-bit form: one code path, at the cost of doubling a MIXED chunk to 4 KB.
  Measure: the matter bench's counts unchanged and its timings within the usual run-to-run spread, and the memory of the
  frame test's largest block (129 x 129 x 65) noted before and after.
- The 2D grid stays the world's footprint: placement, nesting, extents, the floor's shape and the CELL view's 2D fields.
### 5.2 Physics
- `CollideStatic` tests a body's pieces against the volume's chunk boxes under it, the same test matter bodies use now
  (closed faces included), beside the floor and walls. `CollideBlock` and `World3d_IsBlockCell` are retired for 3D
  worlds.
- `StaticWorldKey` hashes the revisions of the chunks under a body instead of its block pattern, so contact reuse holds
  while those chunks are unchanged.
- `World3d_RayCastStatic` uses `MatterGrid_RayCast` for the volume.
- Absent cells (decided, section 8) are outside the world: the border walls follow the footprint, so an absent cell is
  a wall column of unlimited height, as the grid's edge is, not a block 1 unit tall. This matches 2D worlds, where an
  absent cell is a solid wall, and keeps the floor whole (nothing falls out of a world). A hole in a floor is made by
  leaving volume cells empty above a lower floor, not by removing the footprint.
- Static bodies' seams (`world3d_seams.c`) can also close faces against volume cells later (a static panel standing on
  painted ground).
### 5.3 Drawing
- The volume draws from its chunk quads with the tile looks, lit and shadowed like blocks are now.
- Chunks outside the camera's view are skipped (a box test per chunk). Optionally the quads of unchanged chunks are kept
  in a vertex buffer instead of submitted each frame, if the profiler shows submission cost.
### 5.4 Editing
- A 3D cell paint tool paints and erases cubes at a layer, or on the face under the pointer. The matter paint tool's
  brush and face picking are most of it.
- Painting past the grid's edge grows the 2D grid and the volume together (the resize in 4, item 3). Raising Res z
  (layers) grows the volume upwards.
- The CELL view shows the picked cell's layer and material.
### 5.5 Saving and migration
- New: the volume's cells, run-length encoded as matter's are, in the 3D world's record. A scene format change.
- Migration: an older scene's solid cells become layer 0 of the volume, which is exactly the blocks they made before, so
  those scenes load and behave the same (the self-check's save, load, save must still match, and the solver test's
  solid-block sections must give the same output).
- One deliberate change: an absent cell was an invisible block 1 unit tall that a body could stand on; it becomes a wall
  of unlimited height (5.2). A scene with absent cells in a 3D world changes there, and the solver test's absent-cell
  results change with it.
### 5.6 Later: a destructible world
Breaking volume cells reuses the matter break, with island checks over the box around the break only. Cells still
joined to the ground stay; a group cut off falls as a matter body. Not part of the first stage.
## 6. Fluids on the world volume (proposed)
The reactor design this supports (from the planning discussion):
- **Contents, while intact.** A FLUID component on the reactor holds each fluid's amount, and a pressure state (liquid
  volume, gas amount, temperature, headspace; ideal gas for the gas). It adds to the reactor's mass and centre of mass.
  The interior is found once per break by a flood fill of the empty cells from the reactor grid's edge.
- **Leaks.** After a break, interior cells that now reach the outside are holes. A hole below the liquid level leaks at
  the orifice rate Q = C A v (C about 0.61), v = sqrt(2 (p / rho + g h)); above the level it vents gas. The jet's
  reaction pushes the reactor (rho Q v).
- **Jets (shortcut).** A jet is traced as a ballistic curve, a few `World3d_RayCast` segments per step; the first thing
  it hits takes its force and damage (from rho v^2 / 2 and the fluid's properties). The visible drops are cosmetic.
- **Spills.** Where a jet lands, its fluid goes into the world volume's cells as a per-cell volume, in a store with the
  matter grid's chunk layout (a fluid chunk exists only where there is fluid). Each step a cell's fluid falls into the
  cell below when it has room, then spreads to its neighbours (faster for runnier fluids); solid volume cells, the walls
  and the floor stop it. Settled chunks sleep, and updates can run at 10 to 20 per second. Rooms flood, tanks fill and
  fluid pours off ledges.
- **Depth.** Buoyancy, drag and drowning read the fluid in the cells a body occupies; a breath timer on the body counts
  down while its head is below the surface.
- **Hazards.** A fluid type carries what it does to what it touches (corrosive, hot, toxic: damage per second at full
  contact, by damage type). A body in spilled fluid, or hit by a jet, takes it. This replaces the cell HAZARDOUS flag in
  3D worlds; the 2D cell flag is left as it is for 2D worlds (it has no effect anywhere today).
- **Without the volume.** If the world stays a floor grid, the same store works one layer deep: puddles on the floor and
  block tops only, and no flooding above floor level.
## 7. Plan
Each stage works on its own and is verified before the next.
0. **8-bit cells (done).** Every matter grid holds one byte per cell (5.1). The palette of a matter object stays at 15
   entries, so a MatterComponent keeps its size and saves are unchanged. Measured (Release bench): every check ok and every
   pile count unchanged; a MIXED chunk 4 KB instead of 2 KB (the cube benches' one MIXED corner chunk adds 2 KB); the
   collision boxes' first build was about 20% slower until it read UNIFORM chunks from their record instead of cell by
   cell, after which it is about 25% faster than before (128^3 cube: 3.3 ms before, 2.4 ms after); create + fill about
   15% faster. The solver, ray pick, piece pick, camera and scene tests give identical output, and the user's matter scene
   (224 entities) saves, loads and saves again identically.
1. **World volume, non-destructible, behaving as the blocks do (done).** As built: layer 0 MIRRORS the 2D grid's solid cells
   (`Space2d.revision`) rather than replacing them, so the 2D cell tools, the CELL view and the scene's `"cells"` keep
   one source of truth for the floor layer and no migration is needed; the volume's own cells (layers 1 and up) get
   their saving with the paint tool that authors them (stage 2), as nothing can make them yet. Measured: the solver
   test's output is unchanged but for one line (the cube on the block wall: z 1.394 to 1.393, tilt 0.08 to 0.02 degrees,
   from merged boxes in place of one block per cell); a new hard section (18) checks a stacked cell, the grid followed,
   raised layers keeping it, a ray on it, and an absent cell as a wall; the matter bench and frame test pass with every
   pile count unchanged; the 3D view draws a scene's blocks as before; the user's scenes save, load and save again as
   before. Planned: The grid owned by World3d, its limit, collision, ray
   casts, static key, drawing with culling, absent cells as footprint walls, saving and the migration from blocks.
   Measure: identical solver test output for the solid-block sections, the self-check on the user's scene, the matter bench unchanged.
2. **Editing (done, but the CELL view).** The cell paint tool paints the volume in the 3D view (click places a cell in front of
   the face met, so cells stack; Ctrl+click empties the cell met), one undoable `CMD_SET_VOLUME_CELL` per edit, growing
   the world like a 2D paint; the volume follows the grid and the layers; its own cells are saved (`"volume"`) and
   undo restores them. Checked in the game: three cells stacked and the top one erased, an undo, and the save, load and
   save self-check with painted cells. Left for later: the CELL view naming a volume cell's layer and tile (a cell
   selection in 3D).
3. **Reactor contents and pressure (done, but the centre of mass).** As built: fluid types are read from the `fluids`
   folder (density, viscosity, colour; acid, oil and water); a FLUID component on a 3D body holds one container's
   contents (fluid type, capacity, liquid volume, gas amount, temperature) with the headspace's pressure from the ideal
   gas law, p = nRT / V (kPa, R = 8.314e-3); the liquid's mass (density x volume, 1 = water's 1 t/m^3) is added to the
   body's mass each frame (`Body3d.contents_mass`), not to its inertia; it is saved as `"fluid"` and edited on a COMP
   card (fluid name, capacity, liquid, temperature, pressure, which sets the gas amount, and the mass, read only).
   Checked: a headless test (`test_fluid`, 12 checks) and all 21 tests pass; in the game, ADD gives a cubic metre half
   full of acid at 101.33 kPa and 0.90 t, a pressure of 500 and the fluid name water commit (0.50 t), and a scene with a
   FLUID loads, shows and passes the save, load and save self-check; the Release matter bench passes with every pile
   count unchanged. Left for later: the liquid's place in the body (centre of mass and inertia), with the leaks of
   stage 4, which need its level.
4. **Leaks and jets (done).** As built (`fluid_system.c`): a FLUID body that is also a MATTER body finds its interior
   while sealed (a flood of the empty cells from the grid's edge; the unreached ones, kept as their box in the body's
   axes, which follow a remake through `Body3d.axes_shift`). When its cells change, the flood is run again, and the
   breached interior's faces onto the outside are its openings, grouped by side (up to six). Each leaks by
   `FluidComponent_Leak` (liquid below the level, gas above, air back in), its depth below a level taken as the interior
   box's lowest share by the fill. A liquid jet is traced as six ray segments of a ballistic curve: the first dynamic
   body takes rho Q v (`Body3d_ApplyImpulse`, new), the static world stops it, and the container takes the same push
   back. Drops are the world's matter debris particles in the fluid's colour. Checked: 6 leak checks in `test_fluid`
   (Torricelli's speed, C A v, pressure-driven flow, venting to the outside's pressure, air in); a new bench check (a
   hollow 1 m cube at 2000 kPa, one wall cell removed: 0.146 m^3 drained in 0.5 s, the box beside it pushed 1.03 m, the
   container 1.92 m back, 60 drops); the Release bench's other checks, pile counts and the frame test unchanged.
   Shortcuts: one level for a turned container from its box; openings of one side merge into one jet; a gas jet pushes
   the container but is not traced; the survey is a whole-grid pass per change of the cells.
5. **Spills in the volume (done).** As built (`world/fluid_spill.c`): a fill (0 .. 1) and a fluid type per
   volume cell, in chunks of the matter grid's layout made only where there is liquid and freed when dry, owned by the
   World3d and following its volume when that is made again. Ticks at 20 a second: liquid falls into the cell below,
   a cell over full pushes up, and a cell gives each lower side neighbour a share of the difference (less for a
   thicker fluid; none below a 1 cm film); solid cells, footprint walls and the volume's edges stop it. A chunk where
   nothing moved sleeps until liquid comes in or the volume's cells change. A jet's end (on the static world or a
   body) adds its liquid, so a leak keeps its volume. Drawn as see-through boxes up to each cell's fill (the top when
   the cell above is dry, the sides where a neighbour holds less), through a box helper the debris particles now share.
   Checked: a new hard section 19 of the solver test (2 m^3 poured over a wall with a gap: all of it kept, on the floor
   layer, round the wall, not in it, settled after 30 s); the Release bench and frame test unchanged. Shortcuts: liquid
   falls along -z whatever the world's sideways pull; one fluid per cell (the receiving cell's type wins). Saved with
   the scene (so in undo steps too) as `"spills":{"fluids":[names],"cells":[x,y,z,f,fill,...]}`; a bad entry is left
   out with a warning.
6. **Damage, buoyancy and drowning (done).** As built (`fluid_system.c`, `FluidSpill_Submerged`): a body's bounds box is
   measured against the spilt liquid (the volume under, its centre, its fluid). It is floated by rho V g up at that
   centre, slowed by drag (the share under, more for a thicker fluid), and hurt by the fluid's `damage_per_second` (a
   new optional fluid key; acid 10) by that share. A jet hurts what it hits by the hazard and by its dynamic pressure
   above 50 kPa. A body with health breathes: with the top tenth of its height under, its 10 s of breath runs down,
   then it drowns at 10 health a second; out of the liquid it regains breath at twice the rate. Defeated bodies are
   removed. A sleeping body that would not float is left resting. Checked: a new bench check (a pool 0.8 m deep: a light
   cube floats at 1.05, a heavy one sinks to 0.40, a diver keeps its health for its 10 s of breath, then drowns to
   49.8); the Release bench, pile counts, frame test and tests unchanged. Shortcuts: the bounds box stands for the
   shape; buoyancy is along +z; one hazard per fluid (the damage type is PHYSICAL, the only one); breath is not saved.
7. **Temperature and reactions (done).** As built (`FluidComponent_Exchange`, `fluid_system.c`): the contents exchange
   heat with 293.15 K surroundings through the walls (a cube's faces of the capacity at 0.01 kW / (m^2 K)), against a
   heat capacity of the liquid's mass times its specific heat plus the gas's; a reacting fluid gives off `heat` kW per
   m^3 of liquid. The step is exact (an exponential towards the balance), and the pressure follows the temperature.
   A FLUID's optional burst pressure (`"burst"`, kPa; 0 never) bursts a matter container once past it: a matter blast
   at its centre (radius 0.75 times the capacity's cube root, pieces at up to 30 m/s), after which it leaks (stage 4).
   New optional fluid keys: `specific_heat` (kJ / (t K), default 4180) and `heat` (kW / m^3, default 0); a Burst field
   on the COMP card. Checked: 7 heat and burst checks in `test_fluid`; the card in the game; the Release bench
   unchanged. Shortcuts: one temperature for liquid and gas; a non-matter container does not burst.
8. **Pipes and valves (done).** As built: pipe fields on the FLUID component rather than a component of their own (one
   pipe leaves a container, any number may arrive): `pipe_to` (the other container), `pipe_area` (m^2) and `valve`
   (0 .. 1). `FluidComponent_PipeFlow` joins the two bottoms: each end's pressure is its headspace's plus its liquid's
   weight (depth as the liquid's share of the bounds' height), plus the pipe's column from the higher end; the end with
   more pushes its liquid (or, holding none, its gas) through the open bore by the orifice rule, a step scaled back by
   the secant so it never passes the balance. Saved as optional `"pipe_to"` (a sid, remapped on load), `"pipe_area"` and
   `"valve"`; edited on the FLUID card (Pipe to, an entity id as a launcher's Target; Pipe area; Valve); drawn as a line
   between the feet, in the liquid's colour, grey when shut. Checked: 4 pipe checks in `test_fluid`; the card in the
   game; a scene with a pipe passes the save, load and save self-check; the Release bench unchanged. Shortcuts: the
   bounds stand for the inner height; the receiver of another fluid keeps its own type; no heat moves with the flow.
9. **A destructible world volume (done, blasts only).** As built (`MatterBody3d_BreakVolume`): a blast
   (`MatterSystem_Blast`: the Blast tool, a bursting container) breaks the world's own cells in its sphere with the
   matter break's rules and fragments, through the 3D body sink with a stand-in parent (a static body at the world's
   origin, unturned, so the volume's cells are already in its axes) and a palette of the default substance in the tiles'
   colours. The sink is ANCHORED (a new `MatterBreakSink.anchored`): what is left of terrain stays where it is, so the
   whole-grid island passes never run on the volume (5.6's island check round the break is left for later; an overhang
   whose support is blown away stays up). A floor-layer cell taken is cleared from the 2D grid's solid cells too, so the
   layer 0 mirror keeps it gone; saving and undo follow from the volume's and the grid's own. Checked: a new bench check
   (a stack and an overhang: 4 cells removed, the floor cell gone from the grid and the mirror, a far cell and the
   overhang kept); the Release and Debug bench, pile counts, frame test and tests unchanged. Left for later: impacts
   breaking terrain (a 1 m cell takes far more energy than a hit has), cut-off groups falling, per-tile substances.
## 8. Decisions
- **Hazards go to fluids.** Volume materials carry their look, SOLID and WALKABLE; hazard is a fluid property (section 6).
- **Cells take 8 bits.** Up to 255 materials per grid, one 8-bit format for every matter grid (5.1).
- **Absent cells are outside the world.** Wall columns of unlimited height along the footprint, not 1-unit blocks and not
  holes in the floor (5.2). Chosen because it matches the 2D rule and the grid's edge, never lets a body fall out of the
  world, and leaves holes to be made with the volume itself.
