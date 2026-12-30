w# Editor Tools (Transform and Geometry Editing)

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**Transform tool** (`editor/transform_gizmo.c`). One tool for 2D bodies and 3D bodies: the toolbar button after geometry edit steps OFF -> MOVE -> ROTATE -> OFF (`CMD_TOGGLE_TRANSFORM`).

On the selection's primary object it draws, in MOVE, an arrow along the world's x (red), y (green) and z (blue, up) and a square between x and y; in ROTATE a ring about each axis (a body: x, y and z; a 2D body: z only).

An arrow drags along its axis (on the plane holding it that faces the camera most), the square across the level plane, a ring turns about its axis through the centre by the angle swept round it (unwrapped, so past a half turn). Ctrl snaps (default quarter units, 15 degrees, tenths; set, with a snap-always chip, a MEDIAN pivot chip and a CELLS chip, in the card a right click on the toolbar button opens: `GRAPHICS_TOOL_TRANSFORM_*`). Esc or a right click during a drag cancels it (`CancelDrag`, `Undo_CancelGesture`).

**Cell snapping** (the CELLS chip, `GRAPHICS_TOOL_TRANSFORM_CELLS`) is for lining up floors, walls and rooms: a snapped move puts the primary object's side nearer to a cell line on that line (`SnapAlongToCells`), along each world axis it moves on. The object's box is the world-aligned box round it at the grab (`TargetBounds`: a body's `Body3d_BoundsCorners`, a 2D body's outline bounds from its height to its extrusion's top). A world's cells are one local unit across and its layers one unit tall, so the lines are the whole numbers. Whichever of the two sides needs the smaller correction wins, so a thin wall goes flush against a line from either side; the rest of the selection moves by the same amount. A move on turned LOCAL axes, or of a piece on its own, snaps by the move step as before.

It works in the object's world-local 3D space, shared by both kinds (a body's position, an entity's anchor and height `z`): rays in through `World3d_RayToLocal` and points out through `World3d_LocalToRootMatrix` and `Camera_ProjectPoint3d`, so it works in the 2D, 2.5D and 3D views. A body is placed through `CMD_MOVE_BODY3D`

(held still while dragged); an entity through `WorldSystem_PlaceEntity` (the entity drag's own placement: clamped to the grid, bounds and space map kept, plane motion stopped) with its rotation (`Body2d_SyncRotation`) and height set as the Transform card does. Handles stay about 80 pixels long; an arrow seen end-on is hidden; the hovered or dragged handle is yellow.

Its input stage runs after the geometry editor's and before selection (`RouteTransformGizmoInput`), with its own drag kind `DRAG_TARGET_TRANSFORM_HANDLE`, so a press off its handles selects and drags as usual. Where two rings cross on screen the nearer pick wins.

**L** switches the handles between WORLD axes and the primary's LOCAL axes (`TransformGizmo_ToggleSpace`; a body's turned axes from its orientation, a 2D body's `local_axis_x` / `local_axis_y` and z); the drag measures along the axes it grabbed with, and a local ring turns the object about its own axis.

**Several objects**: a drag carries every other selected entity or body in the primary's world along (`GatherMembers`, up to 64, since each body move is a queued command): a move shifts them all by the same offset (`MoveMembers`), a turn swings them round the primary's centre and turns each by the same quaternion (`TurnMembers`; a 2D body's rotation follows only a turn about

z). Selected objects in other worlds stay put.

**Prism outline editing of bodies** (`geometry_editor.c`). Terms: a body's collision shape is its PIECES (below); a FOOTPRINT, or prism outline, is how a box or hull piece's shape is held (a 2D outline pushed along the piece's own z), and a convex piece has none (its corners are free 3D points, edited by corner editing).

With the geometry editor on, the selected body's chosen piece (the COLLIDER tab's Collider pieces card), when it is a box or hull, shows a handle at each outline corner on its bottom and top faces, in both views (`GeometryEditor_DrawBodyHandles`, projected with `World3d_LocalToRootMatrix` and `Camera_ProjectPoint3d`).

The footprint is `Body3d_PieceFootprint`: a hull's `hull_points`, or a box's four corners. Dragging a handle slides that corner across the grabbed face's plane (square to the piece's own z), picked by the pointer ray as a body drag is. The body is then rebuilt in place with that piece as a hull (a box becomes a four-cornered hull on its first edit;

`Body3dFields_RebuildInPlace`), so every other corner of every piece stays put in the world, and the corners are put back in their order so the dragged one keeps its index. Its motion is stopped while it is dragged, as a 2D body's is. A drag that would make the footprint concave or fold it is skipped (`FootprintIsConvex`), so corners are never dropped or renumbered.

A sphere piece has no corners and is sized on the Pieces card.

**Corner editing of convex pieces** (`geometry_editor.c`, `body3d_fields.c`). With the geometry editor on and a convex chosen piece, each of its corners has a handle. A grabbed corner slides on a plane through it: by default the one facing the camera (as at the grab), with Shift only up and down (keeping its x, y), with Ctrl only across at its height.

The COLLIDER tab's Corners card lists the corners as editable x, y, z rows (the piece's own axes, from its centre; `sm.body3d.corner0` .. `23`), with + ADD CORNER (pulls the middle of the largest face out by a fifth of the piece's smallest reach) and REMOVE CORNER (the chosen one: the last dragged or typed; at least four stay).

Every edit goes through `Body3dFields_SetCorner`, which rebuilds the body in place with its motion stopped and refuses a move that would stop the corner being a true corner (dragged inside the solid or onto another corner) or flatten the solid, so corners never drop out or renumber; `BuildConvexSolid` keeps the corners' given order for this.

The Vertices card is hidden for a convex piece.

