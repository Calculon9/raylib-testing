# Universe, Worlds, Selection and Nesting

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**World containers** (`world/world.h`, `world2d.h`, `world3d.h`). A world is a node of the universe tree (`World`: kind, grid space, tunnel, gravity, flags, mode, style, bounds, camera marker id). Each kind has its own container that embeds `World` as its FIRST member: `World2d`

(the 2D engine: entities, contact cache, spatial map, scheduled commands, 2D matter debris) and `World3d` (the 3D engine: bodies, solver state, matter debris, z placement).

Kind-neutral code (the universe, nesting, hosting, growth and trim, lighting, the World Manager, the scene codec's world properties, picking) takes `World *`; code that needs the entities or bodies takes the typed container. `World_As2d` / `World_As3d`

(and `World_AsConst*`) are the checked casts (NULL for the other kind); a container converts the other way with `&container->base`. `Universe.worlds[]` is an array of `WorldSlot` unions (one array, because its order is the draw order); `Universe.root_world` is a `World2d`.

`Universe_GetWorldById` returns `World *`, `Universe_GetWorld2dById` / `Universe_GetWorld3dById` the typed container or NULL. `World_Entities2d(world)` is the 2D body array (empty for a 3D world). Files: `world.c`

(neutral: flag names, transforms, `World_InitCommon`, dispatchers), `world2d.c` / `world2d_entities.c` / `world2d_physics.c` / `world2d_contacts.c` / `world2d_contact_solver.c` / `world2d_sleep_wake.c` with `world2d_internal.h`, and `world3d*.c` with `world3d_internal.h`. The scene format is unchanged (`"engine": "2d"|"3d"` picks the container on load).
## State and Ownership

The UI and world systems use global state, including `G_UIState`, the universe, panel instances, and shared frame counters. Selection should go through the central UI selection setters so the selected entity ID, pointer, cell, and callback remain consistent.

There is no separate "current world" state. The context world is derived on every call from the `SelectionSet` primary by `UIState_GetContextWorldId()` / `UIState_GetContextWorld()`

(`ui_system.c`): a world primary is that world, an entity or cell primary resolves to its owning world, and an empty set or stale primary resolves to the root world (the root world's id, never `INVALID_ENTITY_ID`). The World Manager (right panel), debug spawn, world pause hotkey, geometry editor and world-flag fallback all read it.

Creating a world (`CreateNewWorld(true)`) replaces the selection with the new world, so it becomes the context world.

Selection (`TargetRef.as.world_id`, `as.cell.world_id`), command payloads and drag state hold world `EntityId`s, never array indices (delete compacts `Universe.worlds[]`); every consumer re-resolves them through `Universe_GetWorldById`, and a deleted world's id resolves to `NULL`.

World labels in the UI use the id's registry slot (`WORLD #<slot>`, as in the TREE view); the root reads `ROOT`.

The project uses manual memory management. UI elements are allocated from a pool when possible, while collections may own separate internal buffers. Read [OWNERSHIP.md](../../OWNERSHIP.md) before changing allocation or collection lifetimes, especially for embedded collections and shallow disposal functions.

New allocation and copy operations in module code should use the wrappers in `memory/cmemory.h` where an equivalent wrapper exists.

## World Growth

Painting a cell with the cell-paint tool just outside a nested world's grid grows that world's dense row-major `Cell[]` (all four directions, capped at `MAX_WORLD_GRID_DIMENSION` = 512 per axis). Negative growth shifts the integer `Space2d.grid_origin` so cells and entities keep their local coordinates.

Cells, commands, `TargetRef` and selection are identified by ABSOLUTE lattice coordinates (world + `lattice_x`/`lattice_y`), which survive growth; the dense index is resolved at the point of use. Growth happens ONLY in the command drain (`Universe_GrowWorldToInclude`); never call it elsewhere because it reallocates the cell buffer.

Pure helpers live in `include/world/world_growth.h`.

## Nested Worlds

A world can be hosted inside another world (fixed nesting: a hosted world is NOT a physics body in its parent; it keeps its own grid, entities, gravity and container walls in its own local frame, like a root-level world). The hierarchy API lives in `universe.h`.

- **Hierarchy.** The only parent link is the world body's `parent_id` (`world.c`, `World2d_Create`): the root id for a root-level world, the hosting world's id for a hosted one, `INVALID_ENTITY_ID` for the root. `Universe_GetWorldParentId`, `Universe_GetDepth`
  (root 0, cap `UNIVERSE_MAX_WORLD_DEPTH` = 4, total still capped by `UNIVERSE_MAX_WORLDS`), `Universe_GetChildIds` and `Universe_GetDrawOrder` read it. Creation beyond either cap is refused with a warning.
- **Composed tunnel.** `world->tunnel.source_to_dest_mtx` is the LOCAL-TO-ROOT matrix: the parent's local-to-root composed with the world's own local-to-parent (`World2d_BindTunnel`). `ResolveWorldToPixelMatrix`, `ResolvePixelToWorldMatrix` and `ResolvePixelToWorldFrame` are unchanged, so picking, drag, the geometry editor and rendering work at any depth.
  Every path that edits a frame or reorders `worlds[]` (create, drag, basis edit, grow, trim, delete and compaction) calls `Universe_RebindSubtree`, which rebinds a world and its descendants parents first by walking the tree (never array order). `uni_coords_center` mirrors `frame.origin_in_parent` and is therefore PARENT-local;
  `world->bounds` is the ROOT-space AABB of the composed grid rectangle.
- **One extent.** A world's extent is its grid rectangle `[grid_origin, grid_origin + (columns, rows))`; `NewSpace2d` sets `frame.local_min/max` to it.
- **Picking.** `Universe_FindWorldAt` returns the DEEPEST world under a root-space point. Each world is tested in its own local space with the true inverse of its composed matrix (`Universe_WorldContainsRootPoint`), so shears and rotations are exact at every level. A point over an absent cell of a child still resolves to the child.
- **Draw order.** The universe renderer draws pre-order depth-first (a parent, then each hosted world and its subtree), so a child is never hidden behind its parent. No clipping is needed.
- **Footprint policy.**
  A world hosted in a non-root world must sit on whole cells of EVERY non-root ancestor: axis-aligned basis, cell size a whole number or 1/n, integer origin, and grid edges on whole ancestor cells (rules A1-A4, evaluated on the placement that excludes the ancestor's own frame), and its grid rectangle must lie inside the direct parent's grid over PRESENT cells, clear of siblings
  and of parent entities (F5-F8). `Universe_ValidateHostedPlacement` is the single validator; it first snaps the proposal (`1/3` typed as `0.3333` becomes exactly `1/3`). The covered parent cells are carved ABSENT (absent cells are solid walls, so parent entities cannot enter) and restored on delete. Root-level worlds are exempt.
  A hosted world never grows; the paint scan skips it. A refused creation, move or basis edit changes nothing and logs. Painting a parent cell under a footprint is refused (`CMD_ADD_CELL`), and trimming a parent keeps every child footprint.
- **Delete and promote.** Deleting a world restores its footprint (tile type 0) and promotes its children to its parent: each child's frame becomes `L2P(deleted) x L2P(child)`, so its root-space matrix is unchanged, and its footprint is re-carved in the new parent. The every-ancestor rule guarantees promotion is always valid.
  A batch containing both a parent and its child gives the same result in any order.
- **Pause cascade.** `Universe_IsWorldPaused`: a world is simulated only while it and every non-root ancestor are unpaused. New worlds start paused. Other flags do not cascade, and `WORLD_FLAG_VISIBLE` is still unread (nothing hides a world today).
- **Drag.** Walking from the deepest world under the pointer up through its ancestors, the first selected world decides the drag target (so a parent covered by a child can be dragged); a selected non-draggable world gives no drag.
  A root-level world follows the pointer live (`Universe_SetWorldOrigin`, root-level only); a hosted world is not changed during the drag and a ghost outline follows the pointer instead. Dragging a world moves its whole subtree because child frames are parent-local. The root is never draggable.
- **Drag to nest / un-nest.**
  On release inside the game viewport, `Universe_ResolveWorldDrop` picks the deepest world under the pointer with the dragged world's subtree excluded (the root when none) and plans the placement with `PlanReparent`: over a world it nests (or moves within the same host) at the closest valid whole-cell origin (Chebyshev rings up to `HOSTED_DROP_SEARCH_RADIUS` = 8 cells, nearest to
  the exact position within the first ring that has a valid cell); over empty space a hosted world un-nests with its on-screen placement unchanged. The depth cap counts the whole subtree, and a world can never be moved under its own descendant.
  The move is applied by `CMD_REPARENT_WORLD` -> `Universe_ReparentWorld`, which re-plans (authoritative), restores the old footprint (tile type 0), carves the new one and rebinds the subtree. With no valid position the drop is cancelled (a root-level world returns to its start). Releasing a root-level world over another world now nests it (or springs back).
  While dragging, the landing footprint is outlined in the `ACTIVE` role colour, or the host grid in the `DANGER` colour when nothing fits.
- **Marquee.**
  A world is selected by a marquee only when the marquee ENCLOSES it (its bounds, or on screen the outline a raised world is drawn with, lie wholly inside the box); objects are selected by overlap. So a marquee over part of a world, or wholly inside one, selects the objects it touches and not the world, and a group of objects can be boxed and deleted without taking its world with it. An enclosed world stands for everything in it (its drag moves its bodies and nested worlds, its delete deletes them), so the marquee selects only the OUTERMOST enclosed world: its bodies and nested worlds are left out (`MarqueeEnclosesWorld`, `HasEnclosingWorld` in `world_system.c`). Box a world's contents from inside it, or Ctrl-drag inside an already-selected world, to select them. A marquee wholly inside a world scans only the deepest such world's entities, plus any world it encloses whole. 3D bodies are selected too (`AddMarqueeBodies3d`, `world_system.c`): for every 3D world, a live, selectable body (`ALIVE | SELECTABLE`, as `World3d_RayCast` requires) is added as a `TARGET_KIND_ENTITY`
  ref when the pixel box round its projected bounds overlaps the marquee, the same overlap (not containment) rule 2D bodies use against their bounds. The box is `Target_Body3dPixelBounds` (`target_resolver.c`): the 8 corners of `Body3d_BoundsCorners`
  (the body's local bounds, posed) through `Target_ProjectWorldPoint`, the one world-local-to-pixel projection the transform tool's handles share; corners behind the camera are left out. Bodies are tested wherever they are drawn, before the "marquee wholly inside a world" filter, because that rule works on ground footprints. Ctrl/Shift union with the selection as for 2D.
- **Clicking a world's floor** (`ClickTargetOf`, `universe_system.c`). The resolver names the present cell under the pointer (a body wins over it, an absent cell or empty space names the world). The first click on a world's floor selects the WORLD, as the first click on a body selects the whole body; once that world, or one of its cells, is selected, a click on its floor selects the CELL under the pointer. A press on a selected world's floor that drags moves the world. Ctrl/Shift click toggles what a plain click would select. The root world follows the same rule.
- **Choosing a collider piece by click** (2D and 3D bodies alike). `Target_PickPieceAtPixel(universe, body_id, pixel)` (`target_resolver.c`) is the one "piece under the pointer": a 3D body casts the camera's screen ray in its world's frame through `World3d_RayCastPieces`; a 2D body goes through `PiecePick_Body2d`
  (`world/piece_pick.c`, pure maths, tested headlessly), which hit-tests each piece's outline as a prism through the matrices the world is drawn with (`ResolveWorldToPixelMatrix`, raised by the body's `z` with `HeightColumnForDrawing`, walls up to the extrusion height under the tilted camera; the flat ground outline the collider view draws also counts for a raised body).
  The nearest hit wins (the matrix `w` is the depth; the lowest index wins a tie), so a raised or extruded 2D body is picked where it is seen.
  Gestures (`GamePress.choose_piece`, `CommitClickSelection` in `universe_system.c`): a plain click (no drag) on a body that is already selected chooses the piece under the pointer and, as any plain click does, makes that body the whole selection (so the primary); the first click on an unselected body selects it whole and leaves the chosen piece alone;
  Alt+click (`InputFrame.alt_down`) selects the body and chooses the piece in one step. Ctrl/Shift click is the toggle-click and never chooses. A drag on a selected body still moves it. Works with the transform tool on or off (a press on a gizmo handle keeps priority). The chosen piece is `PanelShared_ChoosePiece`'s view state, not an edit: no undo step.
- **Crossing worlds.** Entity drags and portals use `World_MoveBody`; the drop target is the deepest world with a present cell under the pointer (a hole hands the drop to the parent, up to the root), and the entity's `parent_id` becomes that world's id.
- **Entry rule** (`World.entry`, `world/world_entry.h`; World Manager FLAGS view, Entry chips, applied to every shown world). OPEN (the default): any body may move in or out, and one of the other kind is converted (a 2D body becomes a 3D body). SAME KIND: only a body of the world's own kind may move in; any may leave. CLOSED: nothing moves in or out.
  Every move between worlds asks `World_AllowsMoveBetween`: `World_MoveBody` refuses (the body stays where it was), `PortalSystem_RequestTeleport` rejects the teleport, and both drags (`WorldSystem_DropAllowed`) keep the body in its own world and show the reason on the status line. The rule does not limit editing inside a world (spawning, the create menu, paste). The root world is always open. Saved as the world key `"entry"` (`"same_kind"` / `"closed"`; absent = open).
- **UI.** NEW WORLD always creates a root-level world (nest it by dragging). The World Manager PROPS card shows `Origin` (in the parent's lattice units) and `Hosted` (`ROOT d<depth>` / `W#<slot> d<depth>`), the info strip prints `Child d<depth> #<slot>:` over a hosted world, and diagnostics label the child origin and local coordinates.
  The TREE view's six slots (entity, four worlds, root) fit the depth cap.
