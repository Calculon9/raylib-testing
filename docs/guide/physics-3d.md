# 3D Worlds and Physics

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**Axes convention.** In body space +z is up and +x is forward, in 2D and 3D alike: a 2D entity's local_axis_x, a 3D body's own x axis, a launcher's LOCAL aim and (in play mode) the played body's facing. A render mesh declares which body axis its front faces (MeshComponent.forward, entities/mesh.h), so a mesh made for another axis is turned by the mesh component, never by an exception in body logic.
**3D worlds** (`world/world3d.h`; implementation split over `world3d.c` (life cycle, body management, broad phase, the step), `world3d_collide.c` (collision detection: the static world, spheres, convex polyhedra, matter cells, the per-pair dispatch; called from the step as `CollideStatic` and `CollidePair`), `world3d_solver.c`

(wake rules, touch events, solve, sleep islands) and `world3d_raycast.c` (ray casts and picking), sharing `include/world/world3d_internal.h`; bodies in `physics/body3d.h`, implemented in `body3d.c` and `body3d_convex.c` (the convex hull and the shared solid store; they share the private `physics/body3d_internal.h`)).

A 3D world is an ordinary world (`World2d`: grid, frame, flags, mode, components, World Manager, saving) whose `kind` is `WORLD_KIND_3D` (`world/world_kind.h`) and which owns a heap `World3d`

(`World3d`, made by `World3d_Create`, freed by `World2d_Destroy`) holding its rigid bodies and solver state; the world loop dispatches on the kind (`World3d_Update` instead of `World2d_Update`, in `UpdateWorldSimulation`). A `Body3d` is a sphere, a box or a hull (a convex prism: a footprint of up to `BODY3D_MAX_HULL_POINTS`

(16) corners extruded straight up, the 3D form of a 2D footprint and extrusion height): position (its centre of mass), orientation (`Quaternion3d`), linear and angular velocity, inverse mass and the inverse inertia tensor about its own axes (`Body3d_Make`: solid sphere 2/5 m r^2, solid box m/3 (b^2 + c^2); a hull's footprint is replaced by its convex hull, moved so its area

centroid is at 0, 0, and its full tensor is integrated from the footprint's second moments, with the x-y product of inertia for an unsymmetric footprint), restitution, friction, `sensor`, sleep state and colours.

The surroundings come from the world's grid: the floor z = 0, the border as four upright walls of unlimited height, every absent cell as a footprint wall of unlimited height (`World3d_IsFootprintWall`: absent cells are outside the world, as in 2D; a column from the floor to above the body, `CollideFootprintWall`), and the world's VOLUME (`world3d_volume.c`, `World3d_Volume`): a static matter grid of one cell per unit, columns x rows x layers, its cell (0, 0, 0) at the grid's corner on the floor, made with its own limit (`MatterGrid_CreateWithLimit`) and never broken. Its layer 0 mirrors the 2D grid's present SOLID cells (material = tile type + 1, `World3d_MaterialOfTile`), so the 2D cell tools, the CELL view and saving work on it unchanged; the layers above are its own (authored from stage 2 of `../WORLD_VOLUME_ARCHITECTURE.md`). `World3d_SyncVolume` keeps it in step: once a frame for every 3D world after the command drain, scene service and undo (`world_system.c`), and at the start of every `World3d_Update`; a different size, corner or layer count makes it again keeping the upper layers by lattice position, and a new `Space2d.revision` (bumped by `Space_NoteCellsChanged` wherever a cell is edited) mirrors layer 0 again. Bodies collide with its chunks' collision boxes (`CollidePieceWithGrid`, as a matter body's cells, in the world's frame), whose faces against other matter, the floor, the border and footprint walls are closed (`VolumeBoxWalls`), and a ball is kept off closed faces as at a seam; contacts are BLOCK touches keyed by the box's column. `StaticWorldKey` hashes the footprint walls under a body and the volume's revision. Rays (`World3d_RayCastStatic`) meet the border, the footprint walls and the volume (`MatterGrid_RayCast`); it is drawn from its merged quads in its tiles' looks with each top cell's edges in the grid line colour, and it is marked in the matter grid collection. `World3d_RayCastGrid` (cell picking) still names the 2D cells, with the floor layer's blocks `WORLD3D_BLOCK_HEIGHT` (1) tall.

**Painting the volume.** In the 3D view the cell paint tool paints a 3D world's volume (`PaintVolumeCellAt` in `universe_system.c`): the pointer's ray is taken into every visible 3D world and the nearest volume cell or floor it meets wins (`World3d_PickVolumeCell`: the cell met, and the empty cell in front of the face met). A click places a cell of the active tile there (on the floor: on layer 0), so cells stack; Ctrl+click empties the cell met. Each edit is one `CMD_SET_VOLUME_CELL` (`VolumeCellCommand`: world, lattice x, y, layer, tile, fill), an undo step, which shares the 2D cell commands' preparation (`PrepareCellEdit`: the root and hosted-footprint refusals, and growth when the new cell lies beside the grid); a filled cell makes the floor cell under it present; a layer 0 cell is the 2D cell's SOLID flag and tile; a layer outside the world's layers is refused (raise Res z). Outside the 3D view, and off every 3D world, the 2D cell paint runs as before. **Saving:** a 3D world with cells above the floor writes `"volume":{"palette":[tile names],"runs":"idx:count,..."}` after its `"cells"` (x fastest, then y, then z from layer 1; index 0 empty, index i palette[i - 1] by tile name, an unknown name reading as the default tile with a warning), validated with the world and applied once the volume is made at the loaded size; the run decoding is the cells' (`SceneRuns_Decode`). No schema bump: an older file has no key and an older build ignores it (it is in the migration's known keys).

A proposed volumetric world grid (stacked cells, reusing the matter grid) and the fluids built on it: [../WORLD_VOLUME_ARCHITECTURE.md](../WORLD_VOLUME_ARCHITECTURE.md).

**Seams between static bodies** (`world3d_seams.c`). Static bodies laid side by side (floor tiles, wall panels, a room's pieces) act as one surface, as blocks do: a face of a static piece is CLOSED when faces of other static pieces lying against it (the same plane within `SEAM_PLANE_TOLERANCE` 1 mm, facing the other way) cover all of it, or when it lies on the floor facing down. Coverage is exact: the face is projected into its plane and each covering face is cut away in turn (the part outside each of its edges is a convex piece tested against the rest); a leftover thinner than the tolerance, the lip of a tile raised a fraction of a millimetre, counts as covered. Detection treats closed faces as a block's: never a contact face, and no face, edge or sphere push may come out through one (`PushKeepsToOpenFaces` in `CollidePolyhedra`, `KeepSphereOffClosedFaces` for a ball, whose normal loses its part out through a closed face it touches). The faces are found once per static layout (`World3dSeams_Update`: a key over every static body's index, shape and pose) and folded into each static body's shape key, so contacts kept from an earlier layout are not reused. Matter bodies and sensors take no part (a matter body's cell boxes have closed inner faces of their own). The solver test's section 17 slides a box and rolls a ball across four tiles, every other one 0.4 mm higher.

**Height.** The grid's z resolution is `World3d.layers` (cells, default `WORLD3D_LAYERS_DEFAULT` 5, clamped to 1 .. `WORLD3D_LAYERS_MAX`, the same 512 as a grid side; set only through `World3d_SetLayers`), so a 3D world spans local z 0 .. layers as it spans its columns and rows. The top is open: no ceiling, the walls keep their unlimited height and the physics never reads it. It is the world's nominal extent for the axes gizmo (below) and the transform tool's cell snapping. With the axes gizmo on (F1 or the toolbar), each nested world draws its own axes in both views (`DrawWorldAxes3d` / `DrawWorldAxes2d`, the body axes' colours): x and y from the grid's first to its last cell line through the world's origin, and for a 3D world z from the origin up to its layers, each with its head at the far end; the root world's axes are the universe axes.

Gravity is `(gravity_x, gravity, -height_gravity)`: the 2D world's two pulls with the 3D world's own x component in front (`World3d.gravity_x`, default 0, set by `World3d_SetGravityX`, clamped to +-`WORLD3D_GRAVITY_X_MAX`; y stays the world's `gravity`).

**The step** is fixed (1/60 s from an accumulator, at most 4 per frame; a debug step of a paused world runs one) and follows the 2D solver's structure, sharing its settings (`ContactSolverConfig_Default`, with 8 velocity iterations instead of 4) and its warm-table hash (`ContactWarm_Hash`): gravity (awake bodies), detect (sleepers included; contacts keyed by pair or static part

and the feature), wake, touch events, bounce targets measured before any warm start, warm start, velocity iterations (two-tangent friction clamped to the Coulomb cone, accumulated normal impulse >= 0, restitution only above the threshold, friction and restitution combined by geometric mean), NGS position iterations (linear, by projection) over the contacts with an awake body, integrate, store

the warm table (unsolved contacts keep their stored impulses), sleep.

Collision: sphere against sphere, planes, boxes and hulls (the exact nearest point of the prism in its own axes); a box's or hull's corners against planes; and any two of box, hull and block as convex polyhedra (`CollidePolyhedra`; every solid is a prism, a box a four-sided one) by separating axes: every face normal of each and the cross products of their edge directions (n + 1

per prism; near-parallel pairs skipped); a face axis clips the incident face to the reference face's sides, keeps the points below it with stable ids and reduces them to four (deepest, furthest from it, widest on each side); an edge axis gives one contact at the closest points of the two support edges; faces preferred; a block's closed faces can neither be the contact face nor

give the push. **Sleeping**

(islands, the 2D engine's time to sleep `BODY2D_TIME_TO_SLEEP`, slower speed `WORLD3D_SLEEP_SPEED` of 0.05 because 3D bodies roll, measured as the fastest point of the body: linear speed plus angular speed times `BodyReach`): bodies joined by solved contacts sleep together once all have been slow that long; a sleeper is not moved or solved, and wakes (the 2D engine's wake events) when an awake body touches it, when it is embedded deeper than

the wake depth, or when it touches nothing (support lost), repeated until the wake has run through the pile. **Events** (`World3d_Events`, refilled each `World3d_Update`): a touch (body with body, floor, wall or block: a contact key without its feature) that begins or ends, with the begin's fastest closing speed, point and normal. **Sensors**

(`Body3d.sensor`): their touches are detected and reported, never solved.

Checked headless (`tests/world3d_solver_test.c`, which links only the 3D physics files): a stack of four cubes and a 10-cube pyramid come to rest, a tumbling plank settles flat, nothing leaves the world; 480 steps of 11 bodies take 11 ms; a square hull's inertia equals the box's; 16-sided discs dropped tilted and stacked three high come to rest flat; the stack falls asleep (0

contacts solved), wakes when a sphere lands on it and sleeps again; a dropped sphere reports a floor touch at 6.37 u/s (sqrt(2 g h) = 6.4); a sphere rolls through a static sensor box undeflected with a begin and an end; a cube asleep on a block wakes and falls when the block's cell stops being solid.

Drawing: both views draw a 3D world's present solid cells as blocks (top and open sides in the tile's colour or texture, top edges in the grid line colour) and its bodies (boxes with their edges, hulls with their caps, sides, rims and real corners, spheres as 16 x 10 bands) through `gfx3d.h` in the world's lighting: the 3D view in `DrawWorld3d`, the 2D view in

`UniverseRenderer3d_DrawBodies` over its 2D ground. Entities into 3D worlds: a 2D body is never stored in a 3D world (`World2d_AddBody` refuses). The editor makes new bodies only of the world's own kind (`world/world_spawn.h`, see prefabs-textures-extrusion.md): the spawn tool puts a `3d_` prefab on a 3D world's floor and a `2d_` prefab or a create-menu item in a 2D world, and refuses anything else with a status line. Moving a body into a 3D world (a drag or a portal, `CMD_MOVE_ENTITY`, when the world's entry rule allows it, universe-and-worlds.md) makes it a body there:

`World_MoveBody` makes the same bounds and wall checks as for a 2D destination, then detaches the entity keeping its id and components and gives the id to the body `EntityFactory_Body3dParamsOf` maps it to (its footprint, at most 16 corners, as a hull at its extrusion height, a ball for a SPHERE extrusion profile, or one convex piece of the profile's rings for a TAPER or DOME,

thinned to 24 corners, so a cone, pyramid or dome collides as it looks; made in place, so it stands on the floor; its rotation, velocity and spin in the floor plane, mass, textures, colours and SENSOR carried over).

The way back is the same call: a 3D body moved into a 2D world (`MoveBodyOutOfWorld3d`) is detached keeping its id (`World3d_DetachBody`) and becomes the entity `EntityFactory_EntityOfBody3d` maps it to (an upright body's own footprint turned by its turn about z, a tipped one's outline seen from above, a ball a 32-sided circle; its velocity and spin in the floor plane, mass (a

static body: STATIC), textures, colours, glow and SENSOR), given an extrusion of the solid it was when it has none, with its components' entity-level effects applied again; a body moved into another 3D world stays a body at its height.

Dragging a body: when the pointer leaves its world for another (`WorldSystem_ResolveDropWorld`, the entity drag's own rule, holes included), `BodyDrag` queues `CMD_MOVE_ENTITY`; out into a 2D world the drag carries on as the new entity's, into another 3D world as the body's (a refused world is not asked again during that drag).

Turning a body: the PHYS tab's **Rotation** field (`sm.body3d.rotation`) shows and sets its orientation as turns about x, y and z in degrees (roll, then pitch, then yaw;

`Quaternion_ToTurns` / `Quaternion_FromTurns`), and **Shift+drag** on a selected body turns it about the world's vertical axis through its centre by the angle the pointer sweeps round it (`BodyDrag.turning`, `CMD_MOVE_BODY3D`; a Shift+click without dragging is still the toggle-click, and a Shift+drag anywhere else is still the additive marquee).

**Portals** work for both kinds (`portal_system.c` is kind-neutral: one lookup gives a portal's or entrant's world, position, parent, roles and liveness): a 3D world triggers them from its touch events (`PortalSystem_UpdateWorld3d`, after `World3d_Update` and before damage removes bodies), a 2D world from sensor contacts, and the teleport is the same `CMD_MOVE_ENTITY`, so an

entrant changes form when the destination portal is in a world of the other kind. A body counts as a PROJECTILE for a portal's entrant roles when it has a ProjectileComponent, else a BODY.

A portal on a body makes it a sensor and, with `lock_position`, holds it still (no inverse mass or inertia, its mass kept), the body side of the portal's lifecycle (`World3d_ApplyAttachedComponent` / `_DetachedComponent`, called by the registry as `EntityLifecycle_*` is for an entity, and again whenever a body takes an id); a shot touching a sensor is not consumed.

Components follow each kind (`EntityComponent_AppliesTo` with `EntityRegistry_TargetOf`: entity, world or body): a body takes no ROTOR, GEAR or EXTRUSION (its solid is its own shape, edited as its Size on the PHYS tab; an extrusion its id had stays as data and is set from the body's height and roundness when it becomes an entity again), and the COMP view lists and bulk-edits

only what applies to each selected object. A body's SPRITE replaces it in the 3D view as an entity's does (`DrawBodySprite3d`, at its lowest point, turned with it). A 3D world reads its static Restitution and Friction from the world every update, the World Manager counts its bodies (`World_BodyCount`), and NEW's Objects gives a 3D world its starter objects as bodies.

A body also has a 2D body's **gravity scale** (scaling its world's gravity) and **outline width** (window pixels, the entity default), on the PHYS tab (Grav. scale) and the LOOK tab (Line width), carried by the conversions and saved when not the default.

**Body flags**: a body carries the same five flag sets as an entity (`Body3dFlags`: roles, collision mask, capabilities, constraints, status) with the same meaning, so the FLAGS tab edits both kinds (`PanelShared_Read/WriteFlags`), the conversions copy them and the save file writes them with the entity keys. `Body3d_ApplyFlags` derives a body's native state from them:

SENSOR or NO_CONTACT_RESPONSE make it a sensor, STATIC or PINNED hold it still with its mass kept; SLEEPING is the solver's own `asleep`. The solver applies the 2D mask rule to pairs (a sensor is still reported) and the container rule to walls and blocks (WALL);

VISIBLE hides a body (no drawing, no shadow), SELECTABLE and ALIVE gate picking, DAMAGEABLE and ALIVE gate 3D damage and AFFECT_OWNER lets a shot hit its shooter.

The component lifecycle on a body runs the 2D rules (`EntityLifecycle_*`) on a stand-in entity carrying its flags, so a portal or health gives a body exactly the flags it gives an entity; launcher shots take their template's flags. Code that works on ids (selection, panels, components) finds either kind with `Universe_FindEntity`.

The Entity Manager's COMP view works on the selected id, so components can be added to, edited on and removed from a 3D body like an entity (a Launcher to fire, a Light, Health ...); for a body the 2D-only rows (Accel., Momentum, Ang. accel., Basis u / v) and the LOOK tab's Surface and Vertices cards are hidden, the TREE tab lists the body under its owning 3D world

(`ANCESTRY_KIND_BODY3D`), and the FLAGS tab is the same as an entity's. 3D worlds neither nest nor host (`PlanReparent`; the loader refuses a nested 3D world). **Identity:** every body made through `World3d_SpawnBody` (or loaded) has an entity id (`Body3d.id`) from the shared registry, recorded as a 3D body location (`EntityRegistry_SetBody3dLocation`: world and body index;

`World3d_GetBody` resolves it), so components attach to it like any entity's; `EntityRegistry_GetEntity` returns NULL for it (it is not a `Body2d`), so every 2D path skips it. `World3d_RemoveBody` moves the last body into the gap (and updates its location) and releases the id with its components. Contact keys and touches name indices, so `RenumberAfterRemoval` (`world3d_solver.c`) renumbers last step's contacts, warm impulses and touches for the move: the other bodies' touches report no begin or end, they stay warm, and only the bodies that touched the removed one are woken.

A world's destruction releases its bodies' ids. **Commands:** `CMD_MOVE_BODY3D` (`EnqueueMoveBody3d`: position, orientation and motion; wakes the body), and `CMD_DELETE_ENTITY` deletes a body too. **Damage**

(`DamageSystem_UpdateWorld3d`, after `World3d_Update`): the 2D rules' id-level parts are shared (`DamageRules_OwnerAllows`, `DamageRules_ApplyToHealth`); a body with a ProjectileComponent is a dealer: a touch it begins with another body hurts that body by its DamageComponent amount unless it is its owner (a defeated body is removed) and consumes the dealer; touching a wall or

block consumes it; the floor does not (it is where a lobbed shot lands). **Saving**

(`scene_body3d_codec.c`): a 3D world is written with `"engine": "3d"` and a `"bodies"` array after its entities (shape, half extents, hull, position, exact orientation, velocities, mass, textures, sensor, sleep state, colours and the component codec's `"components"`; the sleep state is `"sleeping":true`

(the 2D body's key too), written only for a sleeper, and `"sleep_timer"`, always written, both restored exactly so a loaded body sleeps and wakes as it would have without the reload; a file without `"sleeping"` loads the body awake. Schema 4 renamed the 3D key from `"asleep"`:

`SceneMigrate_3To4` renames it on load, so older files load unchanged (no shipped scene file carries it, so none was rewritten; a re-save writes the new key and schema 4). 3D sleepers count in the load line's "sleeping" figure and in the 120-frame sleeper audit as 2D sleepers do.

A 3D world needs no `sleep_pairs`: its wake rules read the contacts that the first step detects again, not persisted records); bodies take saved ids after their world's entities (`SceneIO_AssignSids`), so references to them (a projectile's owner) remap as an entity's; the loader validates them in phase A, allocates their ids in phase D, builds them (components first) in phase

E, and releases unbuilt ones on failure. **Vertical placement.** A 3D world's `World3d` holds `origin_z` (the root height of its local z = 0; negative sinks it below the root floor) and `scale_z` (a MULTIPLIER on the length of basis u: the effective z scale is `|u| * scale_z`, so the default 1 is the placement from before this existed, scaled bases included).

`World3d_LocalToRootMatrix` is the one place both apply (column 3 z is `|u| * scale_z`, column 4 z is `origin_z`), so drawing, 3D picking, the gizmo, the geometry editor, body dragging and the play camera follow with no change; physics is world-local and never sees them. Set them only through `World3d_SetOriginZ` (finite) and `World3d_SetScaleZ`

(clamped to `WORLD3D_SCALE_Z_MIN` .. `_MAX`, 0.01 to 100). The root world stays 2D and 3D worlds stay root-level, so the values are root-space values with nothing to compose. The 2D view's height scale (`ResolveWorldHeightColumn` in `world.c`) keeps the plain `|u|` on purpose: it draws no 3D bodies, so a 3D world's z fields never apply there.

**Saving:** optional world-level keys `"z_origin"`, `"z_scale"` and `"gravity_x"`, written only for a 3D world when not the default (0, 1 and 0), applied after `World3d_Create`, no schema bump (older files load as 0, 1 and 0; an older build ignores the keys). The `"gravity"` and `"height_gravity"` keys are unchanged. A 3D world's `"grid"` also holds `"layers"` beside `"columns"` and `"rows"` (always written for a 3D world; an older file without it loads the default).

**World Manager:** a 3D world's PROPS tab shows Origin as one vector3 in place of the 2D vector2 row (`wm_origin3`, binding `wm.world.origin3`: x, y are the placement in the parent, drawn read-only through `TextBoxData.readonly_components` and ignored on write, z is the editable origin z, set by `World3d_SetOriginZ`), its GRID tab a Z scale (with a note that a value other than

1 loses sun shadows) and Res as one vector3 in place of the text row (`wm_res3`, binding `wm.world.res3`: columns and rows read-only, as the grid grows by painting, and z the editable layers; the PROPS Res text reads `7x5x5`) and the header sub-line ends in "3D"; its PROPS tab shows one vector3 Gravity for every world, 2D or 3D (`wm_gravity3`, binding `wm.world.gravity3`; it replaced the old Grav. plane / Grav. height float rows and the Grav. y / Grav. z relabelling): x is `World3d.gravity_x`

(a 2D world has no x gravity, so its x reads 0, is drawn read-only through `readonly_components` and a write ignores it), y is `world->gravity`, z is `-height_gravity`, the real signed vector, so ordinary down gravity reads z = -9.8; a write stores `height_gravity = -z`; locked with the other fields. The saved keys (`gravity`, `height_gravity`, 3D `gravity_x`) are unchanged.

The NEW view shows Spawn as a vector3 (`wm_new_spawn3`, binding `wm.new.spawn3`: `next_spawn` x, y and `next_origin_z`) in place of the vector2 Spawn, Res as a vector3 (`wm_new_res3`, binding `wm.new.res3`: `next_resolution` x, y and `next_layers`) in place of the vector2 Res, and Z scale (`next_scale_z`) while the 3D chip is lit. Gravity is one vector3 row (`wm_new_gravity3`, binding `wm.new.gravity3`) for both chips, its query and write following `next_kind`: the 3D chip uses `next_gravity3`

(default `(0, 0, -BODY2D_HEIGHT_GRAVITY)`), the 2D chip uses `(0, next_gravity, -next_height_gravity)` (defaults 10 and `BODY2D_HEIGHT_GRAVITY`) with x drawn read-only and ignored on write (`WorldManager_SyncNewViewKind` sets the lock). All the next_* values are kept by `Universe_Reset`.

`Universe_CreateWorld` gives a 2D world `height_gravity = next_height_gravity`, and a 3D world x on the World3d, y to `world->gravity` and z as `height_gravity = -z`. The spawn point advances by `spawn_step` after each created world (`Universe_CreateWorld`), by design. The layout signature includes the world's engine (`is_3d`), so the 3D-only rows follow the selection.

**Known limits:** picking of worlds, cells and 2D bodies uses the z = 0 ground point, so under a tilted camera a world at z != 0 is mis-picked in the editor (body picking uses the screen ray and is exact); a body moved into a world keeps its local height, so it appears higher or lower in root space by the destination's `origin_z`; there is no per-world block height.

A z scale that differs from the xy scale also stops the world sharing the sun shadow map (it keeps drop shadows). **Editing.** The World Manager's NEW view has ENGINE chips (2D / 3D) setting `Universe.next_kind`; `Universe_CreateWorld` makes a 3D world with `World3d_Create` (no camera marker or starter objects, which are 2D bodies). Picking:

`Target_ResolveAtPoint` first casts the camera's screen ray (`Camera_ScreenRay`) into every visible 3D world (`World3d_PickBody`: the ray in each world's local space by `World3d_RayToLocal`, the inverse of `World3d_LocalToRootMatrix`, the placement shared with the drawing;

`World3d_RayCast`: sphere quadratic, prism slabs), so a body is selected (an ENTITY ref with its id) in either view; the selection code keeps body ids alive (`World3d_GetBody`) and a body's world is its context world. **Raised-world picking:** in the tilted 3D view (`Camera_IsTilted3dView`) the world under the pointer comes from one helper, `Target_PickWorldAtPixel`

(`target_resolver.c`, filling a `PointerPick`): the same screen ray is cast at every visible 3D world's floor and drawn blocks (`World3d_RayCastGrid`, which names the block's own cell for a top or side hit) and at its bodies, the nearest hit wins (`World3d_HitBeats`: deeper world on a tie), and solid ground in front hides a sunken world except through its opening

(`World3d_GroundBlocksHit`). A world the ray misses falls back to the z = 0 ground path (2D worlds, the root, flat view unchanged).

`PointerPick.root_point` / `local_point` are always the pointer on the picked world's floor plane (`ResolveWorldFloorHeight`, the world's origin z), which `ResolvePixelToWorldFrame` also uses, so launcher, geometry editor, entity drag and cell painting read a raised world where it is drawn; dragging a world uses `ResolvePixelToRootOnWorldPlane`

(it slides in its own horizontal plane), and the selection and drop-ghost outlines are drawn at the elevated floor (`DrawWorldOutline`). Hover, click, drag arming, cell paint, the info strip, diagnostics and the camera panel's Pointer and Depth probe all go through it.

Known limits: standing sprites, entity highlights and the sun arrow in a raised world are still placed on the ground matrix, marquee selection tests root bounds, and dropping onto a raised host is judged by xy only. A selected body is outlined in the selection colour (edges, or a sphere's three great circles).

Dragging a selected body (`BodyDrag` in universe_system.c) slides it on the level plane through the grabbed point (`CMD_MOVE_BODY3D` each frame, held still).

MULTI-MOVE, as the 2D body drag (`SnapshotSelectionMotion` in world_system.c): every other selected body in the dragged body's world follows by the same x/y offset from where it was at the press, at its own height and orientation, through the same `CMD_MOVE_BODY3D`

(so each wakes, and what rests on it wakes, as a single moved body does); the whole drag is one undo step (the gesture's press snapshot). Selected objects in other worlds stay put, as in 2D.

A 2D body never lives in a 3D world, so in a mixed selection dragging a body moves the selected bodies of its world and dragging an entity moves the selected entities of its world; the other kind stays where it is. When the dragged body crosses into another world only it moves, as in 2D. The transform tool (below) already moves every selected member of the primary's world;

DELETE and the DELETE button remove it. The Entity Manager's PHYS tab has the same PHYSICS, TRANSFORM and PREFAB cards for a 2D body and a 3D body (the header reads `2D BODY #n` or `3D BODY #n`): a row that exists for one kind only is hidden for the other.

Mass, Restitution, Friction, Velocity, Grav. scale, Position and the LOOK fields are one row each, bound by the shared `sm.entity.*` names (`entity_fields.c`), which read and write whichever kind is selected: a 3D body's through `Body3dFields_Query` / `Body3dFields_Write` (`body3d_fields.c`), a 2D body's from its `Body2d`.

Ang. vel. and Rotation are a float row for a 2D body and a vector3 row (`sm.body3d.ang_vel`, `sm.body3d.rotation`, `BIND_VECTOR3D`) for a 3D body; Rotation is in degrees for both. State, Shape and Size are 3D only; Accel., Momentum, Ang. accel. and Basis u / v are 2D only.

Size is the full size (a sphere's diameter, a hull's footprint scaled); edits rebuild the body (`Body3d_Make` on `Body3d_ParamsOf`) and wake it. A 3D scene is built through the UI: a world made 3D by the World Manager's NEW 3D chip, then prefabs (the `3d_` solids such as `3d_crate`, `3d_cone`, `3d_sphere`, and the rest) spawned and dragged in. Prefab names say what a shape is:

`2d_` is a flat shape (no extrusion: drawn flat in the 3D view), `3d_` a solid (extruded); every prefab works in both kinds of world. **Launch features.** Launchers: F fires every selected body that has a LauncherComponent (`Launcher_FireBody3d`, the 2D rules in 3D:

LOCAL is the body's x axis seen from above, CURSOR the pointer's floor point, TARGET a target body; `aim_angle` turns about z and `elevation` raises the shot; launch speed from the muzzle energy, the shooter's velocity added, recoil, cooldown).

A shot is a sphere body as wide as its template, carrying the template's DamageComponent and a ProjectileComponent owned by the shooter, so `DamageSystem_UpdateWorld3d` applies the shared rules; `LauncherSystem_UpdateWorld3d` ticks the cooldowns and `ProjectileSystem_UpdateWorld3d` removes expired shots. Look: bodies have `emissive`

(saved; drawn unlit), and the LOOK tab's LOOK card edits Fill, Line (colours as text), Line width and Emissive for both kinds.

Textures: boxes and hulls are drawn as prisms (`DrawPrismBody3d`) painted by their TEXTURES with the 2D rules (TOP slot on both caps by `WorldRenderer_TopTextureCoords`, WALL slots on the sides by `ExtrusionTexCoords_*`); an entity's textures come with it into a 3D world; a ball is painted by its TOP slot (its colour, or its texture wrapped round it like a globe).

Lights: a body carrying a point light lights its world per pixel from its centre (its anchor and height offset taken along its height, `CollectWorldPointLights`) and is not lit by its own light; bodies cast floor shadows of every point light (`Body3d_OutlineFromAbove`: their outline from above and their lowest and highest points, through the shared shadow regions,

`NextShadowCaster`). Styles and effects: the global look, post-process effects and cel bands apply to the 3D view as to the 2D; per-world style layers stay 2D-only. Not yet: rotating bodies with the mouse or a field, multi-body bulk edit, portals and moves across kinds, rolling resistance, shadows on walls and bodies (shadow maps).

**Look and collider** (`world/collider_view.h`). Every object has a LOOK (what is drawn: a 2D body's outline, extrusion or sprite; a 3D body's mesh or matter cells, or its pieces when it has neither) and a COLLIDER (its pieces: `Body3d.pieces`, or a 2D body's `Collider2d`).

Colliders are only ever drawn in the collider colour (`COLLIDER_COLOUR`, green; the piece being edited `COLLIDER_ACTIVE_COLOUR`), and no look, selection outline or outline handle uses it.

The toolbar's collider button (the former hull gizmo, `GIZMO_HULL`, whose state is the collider view) steps LOOK (as drawn; only the selection's collider shown) -> BOTH (every collider outlined) -> COLLIDER (every collider outlined over looks dimmed by scaling the world's light, `ColliderView_DimLight`).

The Entity Manager has a LOOK tab (a "Drawn from" line with Fill, Line, Line width and Emissive, and a 2D body's outline vertices) and a COLLIDER tab (one Collider pieces card for both kinds: a Source line (fitted to the outline / mesh, custom, from matter cells, or the body's only shape), piece chips, a Chosen row, shape chips, Size / Offset / Rotation rows, + ADD PIECE and

REMOVE PIECE; with nothing selected it shows "-" placeholders.

Like PHYS, each value row is a pair with one label, a vector3 row for a 3D body (`sm.body3d.piece_*`, `body3d_fields.c`) and a vector2 / float row for a 2D body (`sm.piece2d.piece_*`, `collider2d_fields.c`), the inapplicable one hidden (`StateManager_ShowKindRows`); the Chosen row (`sm.collider.piece`), chips, shape chips and buttons are shared and dispatch by the selected kind

in `state_manager_system.c`. SPHERE / HULL / CONVEX show for bodies only, CIRCLE / POLYGON and FIT PIECES TO OUTLINE for 2D bodies only, BOX for both, and FIT PIECES TO MESH for a body with a mesh; the Corners card is a convex 3D piece's, and the Piece corners card lists a 3D box / hull footprint or a 2D POLYGON's corners).

The transform tool and geometry editor work on the chosen piece only while the COLLIDER tab is open (`StateManager_IsColliderViewActive`); otherwise the geometry editor edits a 2D body's outline (a 3D body's handles are always its chosen piece's, drawn green).

The info strip's status field says what is being edited ("Editing: collider piece 2 of 3", "Editing: look outline", "Editing: whole object") when no save status is showing.

**Compound collision pieces** (`physics/body3d.h`). A body's collision shape is 1 .. `BODY3D_MAX_PIECES` (8) PIECES stored inline (`Body3d.pieces`, `piece_count`), each a sphere, box, hull prism or convex solid with its own `offset`

(body axes, from the centre of mass) and `orientation`; concave shapes are groups of convex pieces (an L of two boxes, a house of a box and a roof prism on its side). One piece at the centre is the single shape of before, and behaves and saves exactly as it did (the headless solver test gives identical results).

`Body3dParams` takes either the single shape fields (`piece_count` 0) or a piece list.

`Body3d_Make` works the mass properties out as one solid of uniform density: each piece's mass is its share of the volume, the centre of mass is the volume-weighted centre (offsets are measured again from it; a hull's footprint centring goes into its offset), and the inertia is each piece's own turned into body axes plus the parallel-axis term.

`Body3d_MakeInPlace` keeps every piece where the params put it in the world (the position moves to the new centre of mass), for edits that reshape a body; `Body3dFields_RebuildInPlace` also moves a render mesh's offset back by that shift so it stays put. Helpers: `Body3d_PiecePose`

(a piece placed in the world), `Body3d_PieceRadius`, `Body3d_PoseCorners`, `Body3d_PieceFootprint`, `Body3d_LocalBounds`, `Body3d_ScaleParams`, `Body3d_PoseOutlineFromAbove` and `Body3d_OutlineFromAbove` (every piece's outline wrapped, for the floor shadow and the 2D footprint).

Detection (`world3d_collide.c`) tests every pair of pieces whose bounding spheres meet with the existing pair tests (`CollidePieces`), and the floor, walls and blocks piece by piece; a contact key is kind 4 bits, body A 16, the other side 18, then the two piece indices (3 bits each) and the 20-bit shape feature, so warm starting follows each piece while a touch (the key without

its feature) stays one per pair of bodies. Ray casts take the nearest piece; point-light shadows (`lighting.c`) and the light-map masks are per piece; drawing draws each piece (or, under a mesh, outlines them when selected); a body moving out to a 2D world becomes the convex outline of its pieces (a lone centred piece keeps its own footprint as before).

Saved as the first piece's `shape`/`half`/`hull` keys plus `"pieces":[{"shape","half","hull","offset","rot"},...]` for a compound body.

The COLLIDER tab's Collider pieces card (shared with 2D bodies) shows for a body: chips choose a piece, SPHERE / BOX / HULL change its shape, Size / Offset / Rotation edit it (in place), + ADD PIECE adds a small box beyond the +x side and REMOVE PIECE removes the chosen one; the Vertices card lists its footprint. A matter body lists its derived hull as one piece (read-only: it comes from the cells) beside any pieces of its own, which are edited, added and removed like any body's and each weigh a palette material, chosen with the Material dropdown (`Body3dFields_SetPieceMaterial`); the body is rebuilt for its new mass and centre (`MatterBody3d_Reshape`). Create one by converting a body to matter (COMP) and adding pieces here.

The body card's Size scales a compound body as a whole (`Body3d_ScaleParams`: offsets and each piece's size along the body axes it lies on) and Shape reads "Compound (n pieces)".

FIT PIECES TO MESH (COMP MESH) replaces the pieces with one convex piece per mesh segment, its corners the segment's vertices furthest out in 26 spread directions (`MeshFields_FitBody`; a flat segment gets the tightest prism instead): the sample house gets an exact box for its walls and an exact pyramid for its roof.

Each fitted piece follows its segment when the mesh is animated (see Pieces that follow segments).

**Convex pieces** (`BODY3D_SHAPE_CONVEX`, `Body3dConvex`). Any convex solid of up to 24 corners.

`Body3d_Make` builds its solid from the corners (`BuildConvexSolid`: every plane through three corners with all corners on one side is a face, planes found twice merged, each face's corners ordered by their 2D hull so corners part way along an edge or inside a face are dropped; edges read off the face loops and grouped by direction) and its mass properties by splitting it into

tetrahedra (`ConvexMassProperties`: volume, centre of mass, and the covariance sum moved to the centre).

The solver's `Polyhedron` is general (corners, faces as corner loops, edges with direction groups), so the separating-axis test, face clipping and edge contacts are shared by blocks, boxes, hulls and convex pieces: a prism is built into it in the same order as before, so prism results are unchanged. Sphere against convex is `SphereConvexContact` (nearest face, edge or corner).

A convex piece is drawn face by face (flat normals, the TOP slot's colour or texture laid flat on each face), outlined edge by edge, cast as a shadow by its corners' outline, and saved as `"points":[[x,y,z],...]` in the body's `"pieces"` (a body whose first piece is convex always writes the list).

The Pieces card's CONVEX chip turns a box, hull or ball into one (its corners, a hull's footprint at both ends, or 18 points round a ball). It has no footprint; its corners are edited by corner editing (below).

**3D broad phase** (`world3d.c`, `FindCandidatePairs`). Detection no longer tests every pair of bodies. Sort and sweep: each body's bounding sphere (`Body3d_BoundingRadius`, plus a 0.001 margin) gives an interval along x or y, whichever the centres spread along more (switching only when the other is 1.5 times wider).

The entries (`World3d.sweep`) stay sorted between steps, so an insertion sort keeps them in order at about linear cost; a new axis or a changed body count sorts afresh with `qsort`.

The sweep pairs each entry with the later ones that start before it ends, keeps those that also overlap across the other axis and in height and hold a dynamic body, and sorts the pairs by (lower, higher) index.

`CollidePair` then runs in exactly the old all-pairs order, so contacts and solver results are bit-identical (the solver test's output and the benchmark's checksums match). If memory runs out, every pair is tested as before.

Benchmark (`tests/world3d_broad_phase_bench.c`, built as `bench_world3d_broad_phase`; spheres falling into a 64 x 64 world, -O2): 100 bodies 0.12 -> 0.05 ms per frame, 500 bodies 2.46 -> 0.29 ms, 2000 bodies 38.7 -> 1.7 ms.

**Shared convex solids** (`body3d.h`, SHARED CONVEX SOLIDS). A convex piece holds a `Body3dConvexId` (`Body3dPiece.convex`) into a store of solids instead of its ~700-byte `Body3dConvex`, so a body is 1892 bytes rather than 7040 (params 1772 rather than 7148).

`Body3dConvex_FromPoints` builds the solid of some corners and returns the held one with the same corners or a new copy (a hash table finds it); `Body3dConvex_Get` reads it. Solids never change: an edit (a dragged or typed corner, ADD / REMOVE CORNER, a resize, `Body3d_ScaleParams`, FIT, a shape change) makes a new solid from the edited corners.

`Body3d_Make` shares a solid that is already centred on its centre of mass and otherwise stores the moved copy (faces and edges carry over by corner index), so remaking a body from its params makes nothing new. Unused solids are freed by `World3d_CollectConvexSolids` at the service point in `UpdateWorldSimulation`

(after the command drain, with the queue empty): once the store holds more than twice what was in use after the last collection plus 64, it marks every live body's convex pieces and frees the rest, reusing their slots. The save file still writes each convex piece's corners, and the loader makes its solid from them.

`Body3dConvex_Shutdown` frees the store at exit. Checked by `tests/convex_store_test.c` (de-duplication, collection, slot reuse) and the solver test (identical output).

**Contact reuse (`world3d.c`, CONTACT REUSE).** Each pair's contacts, and each body's contacts with the static world (floor, walls, blocks, an entry of its own: its index in the high half of `pair`, both bodies the same), are kept as an entry of `World3d.resting` with the bodies' poses when they were detected, valid while the bodies' ids and `ShapeKey` (pieces, flags, matter cell revision) are unchanged and, for a static entry, `StaticWorldKey` (the grid's corner and size and the block cells under the body). `ClassifyReuse` then decides: SAME when both bodies are bit for bit where they were (the contacts are used as they were, as for a sleeping pile), RECYCLED when the bodies have moved relative to each other by less than `WORLD3D_RECYCLE_TOLERANCE` (0.01; `RelativeMovement` = relative translation plus each body's turn times its `BodyReach`), for an awake pair only, with at least one contact and at most `WORLD3D_RECYCLE_MAX_STEPS` (16) steps in a row, else detected afresh. A recycled contact keeps its normal and key (so warm starting is unchanged); its point is carried with each body (its offset from the centre turns with the body) and its depth changes by how far the two points moved apart along the normal; one no longer overlapping is dropped (`RecycleResting`). The entry is carried on unchanged (`CarryResting`), so movement is always measured from where the contacts were detected. After a pair comes to rest it is detected once at its final pose. This follows Box2D v3's contact recycling. The helpers are `FindResting` / `RestingPosesSame` / `ReuseResting` / `RecycleResting` / `KeepResting` / `CarryResting`; sorted by key, one cursor walks them. Reused contacts still take part in waking and touch events. Sleeping judges a body by its fastest point (`WORLD3D_SLEEP_SPEED`). The STATS tab's "3D step ms" card times each part of the step and shows "Pairs found" and "Pairs reuse" per frame.

**Solver bodies and rows (`world3d_solver.c`).** The warm start and the velocity passes work on packed copies, not on `Body3d`: `PackSolverBodies` copies every body's velocities into `World3d.solver_bodies` (one per body, plus one for the static world after them), with the inverse mass and world inverse inertia of the bodies solved this step (zero for the rest, so a rotor's or sleeper's velocity is read but never changed); `MakeRows` works out each solved contact's three rows once (`World3dContactRows`: for the normal and each tangent, r x d and the inverse inertia times it, for both bodies), which also gives the effective masses. A row's speed and impulse are then dot products and scaled adds (`RowSpeed`, `ApplyRowImpulse`); `UnpackSolverBodies` gives the solved bodies their velocities back after the passes. The position passes are unchanged.

**Settled islands (`world3d_solver.c`, SETTLED ISLANDS in `world3d.h`).** Before the velocity passes, `GroupSolverIslands` joins the solved bodies by their solved contacts (union-find in `World3d.island`) and gives each contact row its island; `SleepIslands` reuses these islands after integration rather than building them again. The position passes read the inverse masses from the solver bodies. After each pass from the second on, `SettleIslands` marks settled every island whose largest change in relative speed that pass (`|delta lambda| / effective mass`, summed over the three rows) stayed below `WORLD3D_SOLVER_SETTLE_SPEED` (0.00001); its contacts are skipped in the remaining passes. Islands share no moving body, so this leaves the others unchanged. The passes stop when every island has settled. The STATS tab shows "Solves" (contacts solved, summed over the passes) per frame.
