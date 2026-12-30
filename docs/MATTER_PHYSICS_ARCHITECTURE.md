# Matter and debris physics: investigation and proposed architecture

Written after a report that firing at a matter body, with 70 or more debris bodies awake, drops the frame rate to 30 fps or
lower and recovers when everything sleeps. Everything under "Measured" was taken in this repository with the STATS tab's
profiler cards (see the Frame profiler paragraph in `guide/build-and-layout.md`). Everything under "Inferred" is reasoning
from the code and has not been proven by a test. "Proposed" items are designs, not changes.

## 1. Summary

- The slowdown is real but mostly a Debug-build effect. With all of the scene's debris awake, 3D physics costs about 9.4 ms
  in the old Debug build (`-O0`), 5.1 ms at `-Og`, and 2.6 to 3 ms in Release. The Debug preset now uses `-Og`.
- Inside the 3D step, contact detection between awake bodies is the largest part, then the solver iterations. Resting
  bodies were already cheap because resting pairs reuse their contacts; resting bodies' contacts with the floor and walls
  were not, and now are.
- The structural cause is that every piece of debris is a full matter body with its own cell grid and about 70 collision
  boxes, so a debris pile costs about 13 times a pile of ordinary boxes (benchmark, section 3), and that cost is paid again
  every fixed step for any body that is awake, however slowly it moves.
- A natural fix, giving small debris a single convex hull as its collider, was tried as an experiment and made detection
  about six times slower (section 3). Convex hulls are not cheap in this engine, so the fixes below avoid them.
- Recommended order: contact recycling for slow pairs, a better sleep speed measure, a deterministic parallel narrow phase,
  then an experiment with primitive collider proxies for tiny debris. Section 6 has the plan and the numbers each step has
  to meet.

## 2. How the pipeline works today

One fixed step of a 3D world (`world3d.c`, `Step`):

1. Gravity and world inverse inertia for awake bodies.
2. Broad phase (`FindCandidatePairs`): sort bodies on one axis by their bounding spheres (a matter body's reaches its cell
   box), sweep, then filter by the other axis and height. Pairs are sorted.
3. Detect: `DetectStatic` (floor, four walls, blocks) for every dynamic body, then `DetectPair` for each candidate pair.
   Resting pairs, and now resting static contacts, are reused when both bodies are bit for bit where they were and their
   shape key (pieces, flags, matter cell revision) is unchanged.
4. Wake, touch events, and which contacts are solved.
5. Prepare (warm start) and the velocity and position iterations.
6. Integrate, store impulses, and put islands to sleep.

A matter body (`matter.h`, `matter_grid.h`, `world3d_collide.c`) keeps its cells in a grid. Collision uses each chunk's
cached boxes (`MatterGrid_ChunkBoxes`), a greedy merge of the cells. The grid also derives one convex hull piece (the hull
of the cells' extreme corners in 14 directions) for the broad phase, the blocks, shadows and ray casts. When a break leaves
islands of 4 or more cells, each becomes a new matter body; smaller ones become particles. A break creates at most 12
debris bodies, but the debris of repeated breaks, and the island splits themselves, add up (your scene had about 200).

Sleeping (`SleepIslands`): a body is slow below 0.05 u/s and 0.05 rad/s, each body keeps a timer, awake bodies joined by
solved contacts form islands (union-find, rebuilt every step), and an island sleeps only when every body in it has been
slow for 0.3 s. Detection of a sleeper against an awake body still runs, to wake it.

## 3. Measured

Scene: `user\saves\quicksave.json` (then in the build folder's `saves\`) (world 5: about 205 bodies, about 990 contacts a step). All times are
averages over one second.

| Build | Frame | Update | 3D physics | Draw |
|---|---|---|---|---|
| Debug `-O0`, debris awake | 24.7 ms (32 worst) | 10.1 | 9.4 (16.8 worst) | 14.4 |
| Debug `-Og`, debris awake | 17.0 ms (24.8 worst) | 5.8 | 5.1 (10.5 worst) | 9.4 |
| Release, debris awake | 16.7 ms | about 3 | 2.6 to 3.0 | about 5 |
| Release, all asleep | 16.7 ms | about 1 | 0.49 to 0.52 | about 5 |

Release, 3D step by phase:

| Phase | Awake | Asleep, before the static fix | Asleep, after |
|---|---|---|---|
| Broad | 0.10 | 0.12 | 0.08 to 0.10 |
| Detect | 1.0 to 1.3 | 0.52 | 0.33 |
| of which static (floor, walls, blocks) | 0.25 to 0.33 | 0.33 | 0.11 |
| Prepare | 0.44 to 0.47 | 0.02 | 0.01 |
| Iterate | 0.98 to 0.99 | 0.00 | 0.00 |

- Contacts stay at 975 to 1000 a step in every state, about five per body, because the limit is 4 per pair and the debris is
  densely packed.
- The matter benchmark (`tools\run_matter_bench.ps1`): a pile of 12 matter bodies with 812 boxes costs 0.907 ms a step; a
  pile of 12 plain boxes costs 0.071 ms. That is 12.8 times, with the same contacts to within ten percent (64 against 56).
  This is the clearest single number for the cost of the cell-box collider.
- Experiment, reverted: making matter bodies below 1,500 cells collide by their derived hull piece instead of their cell
  boxes raised Detect from 1.3 to 7.8 to 8.0 ms in Release. The convex path (`BODY3D_SHAPE_CONVEX`, separating axes with
  edge pairs and clipping) is much slower than box against box with early-outs. This matches the performance note in
  Bepu's documentation that spheres and capsules are fastest, then boxes, with convex hulls last
  ([Bepu performance tips](https://github.com/Yellow-Dog-Man/bepuphysics2/blob/master/Documentation/PerformanceTips.md)).
- Break cost: a break measured 0.5 ms in the Matter row (Release). It is not what makes frames slow.

## 4. Diagnosis

Ranked by how much each is likely to cost. "Confidence" is how sure I am that the cause is real, not how large the gain is.

1. **Awake pairs are re-detected from scratch every step (high confidence).** Reuse needs both bodies asleep and a bit-exact
   pose. A debris pile that is nearly settled but still has a few slow bodies has every pair re-detected every step. This is
   where Detect's 1.0 ms goes when awake.
2. **Sleep is all or nothing per island (high confidence).** One body jittering keeps every body it touches awake. Speed is
   compared with fixed thresholds and angular speed is not scaled by the body's size, so a long thin or large piece is
   judged differently from a compact one. Box2D computes the largest point speed as linear speed plus angular speed times
   the body's extent, which treats all shapes alike
   ([Box2D contact recycling](https://box2d.org/posts/2026/10/contact-recycling/)).
3. **The cell-box collider is expensive per pair (high confidence, measured by the 12.8 times benchmark).** Each debris body
   has about 70 boxes; a pair can test many box pairs, build a pose for each box on demand, and generate contacts that
   `ReduceContacts` then cuts to 4.
4. **The solver does a lot of work on settled contacts (medium).** Iterate is about 1 ms for 1,000 contacts, all warm
   started. Many of those contacts barely change step to step.
5. **Detection is single threaded (high confidence it is possible, not measured).** The 2D world already uses `ExecuteJobs`.
6. **Small costs repeated everywhere (medium).** `CellsOf` does an entity-registry lookup and a grid-store lookup on every
   call, and it is called from the broad phase, `ShapeKey`, `BodyReach` and every narrow-phase entry.
7. **Debug builds were slow (fixed).** `-O0` doubled the cost of everything.

## 5. What other engines do

(Content was rephrased for compliance with licensing restrictions.)

- **Box2D v3 and Box3D: contact recycling.** When bodies in a stack move little relative to each other, the manifold from
  an earlier step is reused. Relative movement is bounded with the conservative-advancement expression (linear plus
  angular speed times extent), the cached normal and anchors stay fixed in world space, and each contact's separation is
  updated from the bodies' movement since the manifold was computed. The author reports that this makes computing contact
  points almost free and improves stability, and that Rapier and Avian have adopted it. The post's own motivation is our
  situation: part of a stack moves and keeps the whole island awake while the rest sits still. See
  [Contact Recycling](https://box2d.org/posts/2026/10/contact-recycling/).
- **Box2D v3: islands.** Sleeping must be decided per island, not per body, or shapes overlap and joints come apart.
  Islands can also be built as persistent structures, not rebuilt each step, and simulated on separate threads. A large
  single island limits multithreading. See [Simulation Islands](https://box2d.org/posts/2023/10/simulation-islands/). Jolt
  uses a parallel union-find (GDC 2022); Box2D found that its atomics made the constraint order non-deterministic, which hurts
  a Gauss-Seidel solver with warm starting, so the order has to be restored.
- **Box2D v3: SIMD and substepping.** The solver is organised for SIMD and uses soft constraints with substeps in place of
  many iterations ([SIMD Matters](https://box2d.org/posts/2024/08/simd-matters/)). Bepu also offers substepping
  ([Substepping](https://github.com/bepu/bepuphysics2/blob/master/Documentation/Substepping.md)).
- **Teardown.** Every object is a voxel volume on a regular grid, so physics and rendering both work on the volume, not a
  surface mesh. Its author rewrote collision detection for voxels, found it cheaper than expected, then optimised it with
  SIMD and multithreading over a long period, and multiplayer relies on deterministic destruction commands because the
  voxel data is too large to send. See the
  [80.lv interview](https://80.lv/articles/teardown-developer-breaks-down-multiplayer-and-voxel-destruction-tech). This
  engine's grid-as-truth design is the same family, and the same lesson applies: the cost is in the voxel collision, and it
  is attacked with SIMD and threads.
- **Unreal Chaos destruction.** Pieces are organised in clusters that break in levels, so fewer collisions are live at a
  time ([clustering](https://dev.epicgames.com/documentation/en-us/unreal-engine/cluster-geometry-collections-user-guide-in-unreal-engine)),
  and fragments can be removed when they sleep or after a lifetime. Community reports describe that stopping a piece's
  physics without removing it still leaves it in the scene, which is why removal and shrinking exist.
- **NVIDIA APEX destruction.** Chunks stay fixed while a path of connected chunks leads to a support chunk; otherwise they
  become dynamic ([APEX destruction](https://archive.docs.nvidia.com/gameworks/content/gameworkslibrary/physx/apexsdk/APEX_Destruction/Destruction_Module.html)).
  This engine already has the equivalent (cohesion pass and island split).
- **Common themes.** Reuse work for things that barely move (recycling, sleeping, clustering). Prefer simple shapes in the
  narrow phase. Keep a deterministic constraint order if the solver is sequential. Parallelise by islands or by independent
  narrow-phase pairs.

## 6. Proposed architecture

Name: **settle tiers with contact recycling.** The idea is that a debris body's cost should fall as it settles, in steps,
instead of dropping to zero only when its whole island is quiet.

### 6.1 Tier model

| Tier | Meaning | Detection | Solver |
|---|---|---|---|
| 0 Live | Moving, or touched recently | Full | Full |
| 1 Settling | Slow for a short time (about 0.1 s) | Contacts recycled while relative motion is small | Full, fewer iterations |
| 2 Asleep | The whole island has been slow for 0.3 s (as now) | Reused while bit-exact (as now) | None |

Tier 1 is new. It captures the awake-but-nearly-still bodies that cost the most now. The grid remains the single source of
truth; nothing here changes saved data.

### 6.2 Steps, in order of value and risk

**A. Contact recycling for slow pairs (generalise `FindResting`).**
- Cache each pair's manifold with the two bodies' poses at detection, as the resting entries do now.
- Reuse the manifold while the relative movement bound is below a tolerance, using the same extent-scaled expression as
  Box2D. Update each contact's depth from the bodies' movement since detection, and keep the cached normal and anchors.
- Never refresh the cache while recycling (the post warns this makes drift). Invalidate on any shape, flag or matter
  revision change, which `ShapeKey` already hashes.
- Contact keys stay the same, so warm starting is unaffected.
- Expected: most of the 1.0 ms awake pair cost for settled debris. (An estimate; the step must be measured.)
- Risk: jitter if the tolerance is too loose. Mitigate with a small tolerance first and the existing stacking tests plus a
  new matter-pile case.

**B. Sleep measure and thresholds.**
- Replace the two separate speed tests with one: linear speed plus angular speed times the body's extent, against one
  threshold. Large and small bodies then sleep consistently.
- Keep island sleeping (as the Box2D article requires). Optionally add a per-substance threshold for debris.
- Risk: low, and it changes when things sleep, so the saved-scene self-check and the sleep tests must still pass.

**C. Deterministic parallel narrow phase.**
- Detection of each candidate pair is independent. Run pairs through `ExecuteJobs`, each job writing its contacts to its own
  slot, then concatenate in pair order, so the contact order is the same as today and warm starting is unchanged.
- The static contacts (per body) are parallel the same way.
- Expected: Detect divided by the core count for awake-heavy frames, with no change to results.
- Risk: allocation inside narrow-phase code (`LArray_Push`) needs per-job buffers; the profiler's counters are already
  atomic.

**D. Primitive collider proxies for tiny debris (experiment first).**
- For debris below a size, collide as a sphere or a single oriented box fitted to the cells, derived data like the hull is.
  Restore the exact cell-box collider when the body is hit hard or when it breaks, since the grid is the source of truth.
- The experiment in section 3 shows hulls are not the right proxy. Spheres and boxes are what other engines find cheapest.
- Must be measured with a micro-benchmark before building (cost per pair for sphere, box and cell-box pairs of the same
  debris), because the first guess was wrong once already.
- Risk: pieces look like they rest slightly off, and a piece resting on a proxy can sink or float by up to a cell. Only
  tiny debris would use it.

**E. Cheap structural wins.**
- Store the matter grid handle in the body, so `CellsOf` stops going through the registry on every call.
- Stop generating contacts past the cap: keep the best 4 as they are found, not after hundreds have been produced.
- Cache each box's pose within a step, not rebuilding it for every query.

**F. Per-body freezing inside an island (research; not recommended yet).** A settled body could be treated as static for
its neighbours and woken by contact impulse above its supported weight. This is the natural next idea after tiers, but the
Box2D author's warning applies: sleeping a body without its island produces overlaps and dislodged joints. Try it only
after A to C, behind a switch, with the stacking tests as the gate.

### 6.3 What I do not recommend

- Hull proxies for debris (measured slower).
- A GPU rigid-body path (very large effort for this engine's scale).
- A new solver (soft-step with substeps) as a first move. It is a valid long-term direction, but the measured cost is in
  detection first, so solver work comes after A to C.

## 7. Plan and acceptance checks

| Step | Gate (Release, your scene, debris awake) |
|---|---|
| A recycling | Detect (pairs) at least halves; Contacts, Warm hits unchanged within 5 percent; tests and bench checks pass |
| B sleep measure | All asleep within the same time or sooner; no body sleeps in mid air; saved-scene self-check passes |
| C parallel narrow phase | Same contact order (a test that compares the contact list with the serial path); Detect scales with cores |
| D proxies | Micro-benchmark shows at least 3 times cheaper per pair before any code is written |
| E | No change in contacts; Detect improves |

Each step is verified with the Debug and Release builds, `tools\run_tests.ps1`, the matter benchmark (11 checks and the pile
counts: 64, 56, 16, 16 contacts with 12 asleep) and the STATS cards: "3D step ms" for the phases and "Physics ms" for
Contacts 3D and Warm hits. The profiler's worst-frame column is the gate for spikes.

## 8. Open questions

1. Is the target 60 fps in Debug as well? If so, `-Og` is not enough on this scene and steps A and C matter more.
2. How many awake debris bodies should one break be able to produce before quality is reduced?
3. Is a slight visible difference for tiny debris (step D) acceptable?

## 9. Status (branch `feature/matter-physics-perf`)

- **Done: static contact reuse** for resting bodies (Static part 0.33 to 0.11 ms with everything asleep).
- **Done: step A, contact recycling** for awake pairs and static contacts (`RecycleResting`). On the debris scene in Release the 3D step went from 2.6 to 3.0 ms (awake) to 1.8 ms while the bodies were waking, Detect from 1.0 to 1.3 ms to 0.64 ms, with contacts and warm hits unchanged (about 990) and 58 percent of the pairs reused in that second. Asleep it is 0.5 ms as before.
- **Done: step B, sleep measure** (`WORLD3D_SLEEP_SPEED`, linear plus angular times reach).
- **Changed:** the matter benchmark's final pile contact counts moved from 64 / 56 to 65 / 60 (12 asleep and the lowest centre are unchanged, all 11 checks pass). With the tolerance set to 0 the counts return to 64 / 56, so the difference is the recycled contacts and the new sleep rule changing the simulation slightly, not a defect in the bookkeeping.
- **Done: step E, measured first.** Temporary counters on the debris scene (removed again) showed where Detect went: per-pair `ShapeKey` hashing cost 0.19 ms a step whether anything moved or not, and in matter-against-matter pairs 86 percent of the 3,710 surface samples a frame lay outside the other body's cell box (only 129 became contacts). `CellsOf` and `ReduceContacts` cost under 0.01 ms, so the planned `CellsOf` cache was dropped. Changes: `ShapeKey` is taken once per body per step (`World3d.shape_key`), and `ReachesCellsBox` skips chunks, boxes and samples that cannot reach the target's cell box (an exact test, so contacts are the same). Results, Release: matter pile benchmark 0.891 to 0.341 ms a step with identical counts; debris scene asleep 3D physics 0.55 to 0.31 ms (Detect 0.34 to 0.09); awake Detect 0.88 to 0.58 ms.
- **Done: Prepare.** Its cost was `MatterBody3d_SurfaceAt`: for every contact with a matter body it searched up to 5 x 5 x 5 cells around the point for the nearest material. A body with one material (all debris here) now returns that substance at once, which gives the same result. Release, debris waking: Prepare 0.73 to 0.15 ms, 3D step 2.9 to 1.8 ms; benchmark counts unchanged.
- **Investigated: Iterate** (about 1.0 ms awake for about 980 contacts, now the largest phase). See section 10.
- **Done: option 1 of section 10, packed solver bodies and precomputed rows** (`World3dSolverBody`, `World3dContactRows`, `PackSolverBodies` / `MakeRows` / `RowSpeed` / `ApplyRowImpulse` in `world3d_solver.c`; 8 passes kept). Release, debris waking: Iterate 1.02 to 0.27 ms, Prepare 0.15 to 0.12, 3D step 1.78 to 0.99 ms. The solver test's output is unchanged apart from its timings (faster) and one rolling sphere at the third decimal (rounding). The matter pile benchmark went 0.323 to 0.197 ms a step; its final contact count moved 65 to 67 (12 asleep and the lowest centre unchanged), which a rounding difference in a pile of tumbling bodies can do.
- **Done: option 2 of section 10, settled islands stop early** (SETTLED ISLANDS: `GroupSolverIslands`, `SettleIslands` in `world3d_solver.c`; `WORLD3D_SOLVER_MIN_PASSES` 2, `WORLD3D_SOLVER_SETTLE_SPEED` 0.00001). The share of passes x contacts actually solved on the waking debris scene was 68.8 percent at a settle speed of 0.001, 76.4 at 0.0001 and 78.1 at 0.00001. 0.001 changed the solver test (a resting pair kept a 0.0005 rad/s spin, a rolling sphere ended 0.03 further on), 0.0001 changed it in the fourth decimal, 0.00001 left it unchanged apart from timings, so 0.00001 is used: about 22 percent fewer contact solves, Iterate about 0.27 to 0.21 ms. The gain is small because a waking pile is mostly one island (every body touches another), so it settles as a whole. The STATS tab shows "Solves" per frame.
- **Fixed:** the profiler's log line was cut off at 512 characters once there were 28 phases; the buffer is now sized from `PROF_COUNT`.
- **Not started:** C (parallel narrow phase, needs a real thread pool: the job system runs jobs one after another), D (primitive proxies).

## 10. Iterate (velocity iterations): investigation

No behaviour was changed. The measurement below used temporary code, since removed.

**What it does.** `VelocityIterations` (`world3d_solver.c`) makes 8 passes (`velocity_iterations = 8`, twice the 2D
solver's, chosen so a stack of four cubes stops rocking) over every active contact, solving three rows each: two friction
directions, then the normal. With about 980 contacts that is about 23,500 row solves a step, or about 43 ns a row.

**Per-row work.** `RelativeVelocity` rebuilds both bodies' point velocities (a cross product each). `ApplyContactImpulse`
checks `IsAwakeDynamic` for both bodies, recomputes each lever arm from the point and the body's position (already stored
as `arm_a` / `arm_b`), and multiplies by each body's 3 x 3 inverse inertia. Each row reads and writes two bodies chosen by
index.

**Memory (inferred, not measured).** A `Body3d` is about 1.9 KB, mostly its 8 pieces (about 190 bytes each) and their
placements, so the velocities the solver needs are spread over about 380 KB for 200 bodies, and each row touches two of them
at scattered addresses, plus a separate inverse-inertia array and a contact of about 150 bytes. 43 ns for about 30
arithmetic operations points to cache misses.

**Convergence (measured).** Release, the debris scene waking, one second (60 steps, 982 active contacts). The total normal
impulse at the end of a step was 2.20. The summed change in impulse in each pass, with the largest single change in brackets:

| Pass | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|
| Sum | 0.367 | 0.163 | 0.076 | 0.032 | 0.017 | 0.010 | 0.006 | 0.004 |
| Largest | 0.163 | 0.094 | 0.075 | 0.046 | 0.024 | 0.020 | 0.021 | 0.013 |

- The change roughly halves each pass. Passes 5 to 8 together move about 0.036, 1.6 percent of the total impulse, at half
  the cost.
- The largest single change stays at 0.01 to 0.02 through pass 8, so a few contacts are still working while most have
  settled. A global "stop when nothing changes" exit would rarely fire. A per-island or per-contact exit could, but would
  change results.
- Warm starting works: pass 1 changes the impulses by 0.37 against a total of 2.2.
- Limitation: only the one waking second was measured (afterwards fewer than 50 contacts were active).

**Options, in order.**
1. **Packed solver bodies and precomputed rows** (industry standard; Box2D keeps a compact array of body velocities for the
   solve). Copy each awake body's velocity, inverse mass and inverse inertia into a dense array indexed per step, solve on
   that, write back. Precompute per row `r x n` and `I^-1 (r x n)` for both bodies in Prepare, so a row is a few dot
   products. Same results apart from rounding. Estimated 2 to 4 times faster Iterate (an estimate). Gate: a test that runs a
   pile with both solvers and compares positions after N steps within a small tolerance, plus the stacking tests.
2. **Fewer passes for settled islands.** Since most contacts settle by pass 4 or 5, an island whose largest change falls
   below a threshold could stop early. This changes results slightly, so the stacking tests and the matter bench gate it.
3. **Substepping (soft step) or a block solver** for face contacts. Both are solver rewrites. Box2D v3 and Bepu use
   substepping in place of many iterations.
4. **Fewer contacts per pair** (the cap is 4). Iterate scales with the contact count, but stacking may get less stable.

## 11. Slimming Body3d: measured, not pursued

A `Body3d` is about 1.9 KB, of which about 1.5 KB is its 8 inline pieces and about 220 bytes their placements; the pose,
velocity, mass and flags are about 150 to 200 bytes. The idea was to move the pieces behind a handle (as convex solids
already are, `Body3dConvexId`) so the loops that walk every body read about 200 bytes a body instead of 1.9 KB. The pieces
are read or written in 319 places across 31 files, so it was measured first.

**Test.** The broad phase's sweep was changed to read only its own packed entries (each entry given the body's centre and
whether it is dynamic) instead of going back to `Body3d` for every candidate pair, which is the access pattern a slimmer
body would speed up. Release, the debris scene: Broad stayed at 0.08 ms a step, asleep and awake, the same as before. The
change was reverted.

**Conclusion.** The large struct is not what costs time now. The solver already works on packed copies (section 10), the
broad phase's sweep did not gain from packing, integration and sleep cost about 0.01 to 0.03 ms, and detection needs the
pieces themselves wherever they are stored. A slimmer `Body3d` would still make whole-body copies (add, spawn, detach, undo
snapshots) cheaper and is a reasonable clean-up for its own sake, but not a performance step. The broad phase's 0.08 ms is
more likely `BodyReach` (a registry and grid lookup and a loop over the pieces, per body per step) and the two sorts.

## 12. Simple colliders for tiny debris (step D): measured, not pursued

The debris in the reported scene is small: of its 177 matter bodies, 108 have a cell box of 64 cells or fewer, all with
0.02-unit cells. A temporary benchmark (since removed) dropped 48 such pieces (4 x 4 x 3 cells, two corners gone, 46 cells)
onto each other for 300 steps, colliding them three ways, all with the cells' mass. Release:

| Collider | ms a step (slowest) | Contacts at the end | Asleep |
|---|---|---|---|
| Their cells, as now (4 boxes each) | 0.134 (0.960) | 265 | 48 of 48 |
| One box the size of the cells' box | 0.106 (1.544) | 252 | 48 of 48 |
| One sphere of the cells' volume | 0.042 (0.157) | 48 | 0 of 48 |

- A box is only about 1.3 times cheaper, short of the 3 times the plan asked for. Tiny debris already collides by only a
  few boxes (the cells merge into about 4), so there is little left to save.
- A sphere is cheaper only because the spheres roll apart and never come to rest (each ends with one contact, on the
  floor, and none sleeps). That changes how debris behaves, so it is not a like-for-like saving.
- Not pursued. The cost that remains with debris awake is spread over every step's phases rather than in one place, and
  the next real gain is the parallel narrow phase (step C, which needs a thread pool).
