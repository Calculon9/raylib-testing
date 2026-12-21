# Report: raised-world picking

Branch `feature/3d-engine`. Commits: `313ab9b` (primitives) and `9d517c5` (call sites). Review verdict: APPROVED, no blockers.

## What changed

In the tilted 3D view, a raised 3D world is now picked, hovered, dragged and outlined at its drawn position (floor at root z = `origin_z`, blocks on top). Before, every pick used the z = 0 footprint.

- `Target_PickWorldAtPixel` (`target_resolver.c`) casts the screen ray at every visible 3D world (floor and drawn blocks, via the new `World3d_RayCastGrid`) and at the bodies. The nearest hit wins. 2D worlds and the root keep the ground path.
- `ResolvePixelToWorldFrame` reads a raised 3D world on its own floor plane. It falls back to the old ground formula when the floor height is 0 or the plane call fails.
- `ResolvePixelToRootOnWorldPlane` gives the root point under the pointer on a world's plane. It drives world drags and the drop ghost.
- `DrawWorldOutline` draws outlines through the corners projected at the floor height.
- Gate G is `Camera_IsTilted3dView` (view_3d and tilt above epsilon). All new behaviour sits behind it, so flat view and the 2D view run the old code.

New primitives: `Camera_TryScreenRay`, `Camera_IsTilted3dView`, `Camera_PixelToPlanePoint`, `Camera_PointDepth`, `World3d_RayCastGrid`, `World3d_PickBodyInWorld`, `World3d_IsDrawnBlock` (shared with the renderer), `World3d_HitBeats`, `World3d_GroundBlocksHit`, `ResolveWorldFloorHeight`.

Diff `a311abd..HEAD`: 17 files, +724 / -175.

## Call sites

### Changed

| Site | Change |
|---|---|
| `ResolvePixelToWorldFrame` (`world_system.c`) | Floor-aware for a raised 3D world. Old formula otherwise and on failure. |
| `WorldSystem_ResolveDropWorld` | First candidate from the pick. Ancestors keep the old point test. |
| Active world on click (`world_system.c` ~1261-1298) | World and local point from the pick. The root-entity test runs only when the pick is not from a ray. |
| `EscalateDragTarget` (`universe_system.c`) | World from the pick, then the existing parent walk. |
| World drag and release (`universe_system.c`) | Initial and current root points from `ResolvePixelToRootOnWorldPlane` of the dragged world. Only xy feeds `Universe_SetWorldOrigin`. |
| Cell paint (`universe_system.c`, `target_resolver.c`) | Step 1 uses the pick's world and cell. Growth uses the floor-aware frame. |
| Spawn tool, popup anchor (`universe_system.c`, `ui_system.c`) | Anchor is `pick.root_point`. |
| `Target_ResolveAtPoint`, `Target_ResolveCellIndexAtPoint`, new `Target_ResolveAtPick` | All go through the pick. A body wins only when `body_t <= t`. |
| Info strip hover, Root and Child readouts | One pick per frame in `InfoStrip_UpdateHover`, kept in a file-static and overwritten each update. Both readouts read it. |
| `diagnostics.c` | Hovered world, child local point and cell index from the pick. The selected-world fallback keeps the frame helper. |
| Camera panel Pointer and Depth probe | Uses the pick and `Camera_PointDepth` only when `from_ray`. Otherwise the old code runs verbatim. |
| Selection outline, drop ghost (`world_renderer.c`) | `DrawWorldOutline`. At z == 0 it calls `DrawSelectionHighlightAABB` unchanged. The danger outline uses the host's floor height. |
| `world_renderer3d.c` block draw | Uses the exported `World3d_IsDrawnBlock`. |

### Deliberately left

| Site | Reason |
|---|---|
| `launcher.c`, `geometry_editor.c` | They convert a pixel to a given world's local frame, so the floor-aware `ResolvePixelToWorldFrame` fixes them with no edit. |
| `HandleInterWorldEntityDrag` entity deltas, body drop (`universe_system.c:166-179`) | Same reason. They go through the frame helper or `WorldSystem_ResolveDropWorld`. |
| 3D body fire cursor (`world_system.c:662`) | Already a local ray against the local floor. |
| Marquee (`world_system.c` ~1093-1161) | A screen rectangle tested against root `bounds`. Its per-world entity rectangles gain the floor-aware frame for free. |
| `PickUprightSpriteAt` | Sprites in a raised world are still placed by the ground matrix. Known limit. |
| Sun arrow, entity highlight, aim line (`world_renderer.c`) | Still drawn on the ground matrix. Known limit. |
| `universe.c` (`Universe_FindWorldAt`, `Universe_ResolveWorldDrop`), `transform_gizmo.c` | Unchanged by design. The gizmo's ray maths already works at height. |
| `world_renderer3d.c:1530` `Universe_FindWorldAt` | Uses the camera focus, not a pointer. |

The review found no remaining `Universe_FindWorldAt` call on a pixel-derived point outside the helper.

## Decisions on the open points

**(a) Shape and home of the shared helper.** Chosen: `Target_PickWorldAtPixel` returning a `PointerPick` (world, root point, local point, hit point, cell, `from_ray`, `t`, body), in `target_resolver.c`. `root_point` and `local_point` are always the pointer on the winning world's floor plane, whatever the ray hit, so a readout cannot jump across a block edge. The nearest `t` wins. A tie goes to the deeper world through `World3d_HitBeats`. A sunken world is hidden by ground only when the ray misses its footprint (`World3d_GroundBlocksHit`). A 2D world hosted on a z = 0 floor stays pickable. Bodies are exempt from ground occlusion, as today.
Rejected:
- Extending `World3d_RayCastStatic`. It has no floor test, needs the origin inside the grid, treats absent cells as solid, returns no cell, and drives the play camera, which cannot be run here.
- Always using the ray, ignoring gate G. At tilt 0 it gives the same cell through different float arithmetic, which breaks "exactly as before".
- Returning "nothing" on a failed ray. It would change today's above-horizon results and the 2D view.
- A global per-frame pick cache. It needs invalidation after queued commands. Instead, hover keeps one file-static pick that is overwritten each update.

**(b) Hover, click and drag share one path.** Hover and click both end in `Target_ResolveAtPick`. Drag arming uses the same helper. Drag motion and release never pick. They use `ResolvePixelToRootOnWorldPlane` for the captured world, so the world stays under the cursor and changes xy only. Drop host detection stays xy-based on the pointer in the dragged world's own plane, and `Universe_ResolveWorldDrop` is unchanged.
Rejected: passing the ground point for host detection and the plane point only for the delta. It tests a footprint the user is not pointing at and needs two points at every site.

**(c) Block side wall to cell.** The cell is the grid cell the walk was in when the ray entered the block's volume. A top, a wall and a block seen from the floor all name that block's cell. The index is `GetIndexFromCoords` applied to the cell centre.
Rejected: taking the cell of the hit point's xy. On a wall the xy lies on the cell edge and flips to the neighbouring floor cell.

**(d) Parallel, behind the camera, horizon.** `Camera_PixelToPlanePoint` and `World3d_RayCastGrid` return false for a parallel ray, t < 0, non-finite values, a zero direction or a singular placement. Callers fall back to the old ground path. A `Camera_TryScreenRay` failure takes the ground path with no body pick. Near the horizon `t` is large but finite, the point lands outside every grid, and no extra limit is needed.
Rejected: returning "nothing" on failure (see (a)).

**(e) Outline for z scale other than 1.** `scale_z` multiplies heights only, and the floor is at `origin_z` for any scale. The outline is the floor footprint at z = `origin_z`, independent of `scale_z`. Corners go through the local-to-root matrix, so rotated or scaled landing footprints stay exact. An outline with a corner behind the camera is skipped that frame.
Rejected: outlining the top of the blocks. It moves with `scale_z` and differs from the floor the pick treats as "the world".

## What was run

| Check | Result |
|---|---|
| `cmake --build --preset debug` on `313ab9b` | OK, no new warnings (recorded in the commit message) |
| `cmake --build --preset debug` on `9d517c5` | OK, no new warnings (recorded in the commit message) |
| Headless `.agents/tasks/raised-world-picking/raypick_test.c` (gcc against `world3d.c`) | ALL PASSED |
| Reviewer | Read the code and commit messages only. Did not rebuild or run anything. |
| In-game verification | **NOT DRIVEN.** The game was never run, with no screenshots and no labtools. The user does this part. |

For this report step I only read the design, review, git log and diff. I ran no build, test or game.

## By-eye checklist for the user

Use the tilted 3D view with at least one world raised (`origin_z` above 0).

- [ ] Click a raised world where it is drawn. It is selected. Clicking the empty ground under where its footprint would be does not select it.
- [ ] Hover a raised world. The info strip hover line and the camera panel Pointer probe name the same world and show matching Root and Child positions.
- [ ] Select a cell on the floor of a raised world, then on the top of a block, then on a block wall. Each selects the right cell, and a wall selects that block's cell and not its neighbour.
- [ ] Two raised worlds that overlap on screen. The nearer one to the camera is picked.
- [ ] Drag a raised world. It stays under the cursor and keeps its height, with only xy changing.
- [ ] The selection outline and the drop ghost sit on the drawn world, not on its ground footprint.
- [ ] Set tilt to 0 (flat view) and use the 2D view. Picking, hover, drag and outlines behave as before.
- [ ] A sunken world can be picked through its opening. A click that goes through solid ground into a pit picks the ground.
- [ ] A 2D world hosted in a z = 0 3D world is still pickable.

## Known limits

- Upright sprites, the sun arrow, the entity highlight and the aim line in a raised world are still placed by the ground matrix, so they do not follow the raised position.
- Dropping a world onto a raised host from another height is judged by xy only.
- Bodies are exempt from ground occlusion, so a body in a pit is still picked through solid ground.
- A body behind a block top is no longer picked, because it is occluded. This is a deliberate change.
- The launcher, geometry editor, marquee and entity drag deltas depend on the floor-aware frame and have not been checked in game.
- Play (eye) camera: gate G follows the user's view flag. The play path is unchanged and not exercised.
- Cost per pick is one matrix inversion and two casts per visible 3D world (at most 16, normally 1 to 3), with no allocation. A press frame can run about 5 picks.
- Non-blocking style note from the review: a closing brace is glued to the next line in `camera.c` (`}// The pixel the 2D path...`) and `world3d.c` (`}bool World3d_RayToLocal`). Both compile.

## Git state

Nothing is pushed. `.vscode/launch.json` and `AGENTS.md` are modified in the working tree only and are in no commit. A stray untracked `design.md` at the repository root is not part of this work and is not committed.
