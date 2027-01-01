# Meshes, Gears and Motors

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**Gear outline** (`CreateVertices_Gear`, `math/geometry.c`; proportions in `math/geometry.h`). 3 .. 16 teeth (`GEAR_MIN_TEETH` .. `MAX_SHAPE_VERTICES / GEAR_POINTS_PER_TOOTH`), 4 points per tooth (root, tip, tip, root): trapezoid teeth with a flat root land between them.

The proportions are the 20 degree stub tooth in modules (addendum `GEAR_ADDENDUM_MODULES` 0.8, dedendum 1.0 = addendum + `GEAR_CLEARANCE_MODULES` 0.2).

The body's width / 2 and height / 2 stay the TIP radius, so gears keep their size, and the drawn module follows from it: module = tip / (teeth / 2 + 0.8), pitch radius = module * teeth / 2 = tip * teeth / (teeth + 1.6), root radius = pitch - 1.0 module (12 teeth: module 0.147, pitch 0.882, root 0.735 tip radii; 16 teeth: 0.114, 0.909, 0.795).

Tooth and gap are equal arcs on the pitch circle; the straight flanks cross it at `GEAR_PRESSURE_ANGLE_DEGREES` (20) from the radial line there. Gears drawn with the same module (sizes in the ratio teeth + 1.6) have identical teeth and mesh at the sum of their pitch radii with 0.2 module between a tip and the root land.

Few teeth close a gap's flanks in before the root circle: 5 teeth raise the land to keep it `GEAR_MIN_ROOT_LAND_MODULES` (0.25) wide; 3 and 4 teeth, where the land would rise above `GEAR_MIN_CLEARANCE_MODULES` (0.1) under a mating tip, keep it at that clearance and steepen the flanks instead (11.3 and 17.8 degrees).

The outline does not use `GearComponent.module` or `pitch_radius` (module * teeth / 2), which stay the authored meshing values (the shipped `2d_gear` prefab: 12 teeth, module 0.1, pitch_radius 0.6; its drawn pitch radius is 0.441 at width 1).

`GearEntity_Create` refuses a tooth count outside 3 .. 16 with a warning (the prefab or popup gear is not created); a scene stores each body's outline points, so a gear saved with the old outline (3 points per tooth, up to 21 teeth) loads with that saved outline and its saved tooth count.

Before, teeth were 3 points (one root point, so every gap was a V, flanks about 35 degrees from radial), 3 .. 21 teeth.

**Meshed gears** (`system/entities/gear_system.h`).

Each frame before physics, `GearSystem_Update` finds the gears that mesh (equal `module`; centre distance between the summed root radii and the summed tip radii of their outlines, plus 2% slack), records both sides in `GearComponent.mesh_partners`, and drives each train breadth-first from its first driver (a gear with an active MOTOR:

`max_torque > 0`) at `w_driven = -w_driving * teeth_driving / teeth_driven`. `World2d_DetectPair` skips two gears `GearSystem_AreMeshed` reports (and marks the pair resolved, like the other pair gates), so their interlocking teeth never collide or push each other apart; every other body still collides with the teeth piece by piece.

Before this, meshing was not implemented (`GearSystem_Update` was an empty loop and the partner list was never filled): two gears placed together collided like any two bodies, and only stayed put because gears are pinned (`lock_position`).

`tests/gear_mesh_test.c` checks engagement, the pair rule, the drive ratio, and that a gear with no motor (or `max_torque` 0) drives nothing. The coupling is kinematic: a load on a driven gear does not back-drive the driver and a second motor in the same train follows the first, so torque-sharing trains are not modelled.

`GearComponent` keeps only the meshing fields (`tooth_count`, `module`, partners, `lock_position`); `RotorComponent` keeps only `lock_position`. The old `is_driver` / `drive_angular_velocity` / `auto_spin` / `spin_rate` fields are gone (see Motors).

**Motors** (`entities/motor.h`, `motor.c`; `system/entities/motor_system.h`, `motor_system.c`; `ENTITY_COMPONENT_MOTOR`). A `MotorComponent {speed, max_torque}` turns a 2D body towards a target angular velocity: `speed` is stored in rad/s (the COMP card shows and takes deg/s), `max_torque` is in N m, 0 = not driving.

It is a motor with a torque limit, not constant power: each step `MotorSystem_Update(world, dt)` adds to the body's `torque` accumulator the torque `I * (speed - w) / dt` (less any torque already accumulated, so a steady load is cancelled) clamped to +/- `max_torque`, i.e. at most `max_torque * dt` of angular impulse per step through the body's inertia.

It reaches its speed in `I * speed / max_torque` seconds, holds it against loads up to `max_torque`, and stalls below the target against a bigger load. Step order in `World2d_Update`: motors (add torque) -> gears (couple driven gears to their driver) -> `Body2d_Integrate`

(alpha = torque / I, advance angle and omega) -> contact detection and solve, so contacts still resist the motor.

Using the torque accumulator rather than writing `angular_velocity` keeps the sleep rules intact (a non-zero torque is "not at rest"); a sleeping motor body with a non-zero speed is woken (`Body2d_Wake`) and an awake one is held short of sleeping (`Body2d_HoldSleep`).

The component is kind-neutral: it is the gear train's driver (a gear with an active motor) and what keeps a rotor turning.

It applies to 2D entities only (`EntityComponent_AppliesTo`, like ROTOR and GEAR: a 3D body's COMP list does not offer it and the registry refuses it); 3D would need a 3D motor system (an axis in the component, a world-space torque through `Body3d`'s inverse inertia, the 3D sleep rules).

Defaults: speed 2 rad/s (the old spin seed), `max_torque` 1000 N m (a body of inertia 0.1 to 10 reaches 2 rad/s within a step or two). Scene and prefab key `"motor": {"speed", "max_torque"}` (radians per second, N m).

A prefab with the old gear keys `is_driver` / `drive_angular_velocity` is read as a motor with a logged warning; a rotor prefab with no motor block gets the default motor; the shipped `2d_gear.json` uses a motor block. The COMP tab has a MOTOR card (Speed deg/s, Max torque N m, two decimals); the status bar names it MOTOR. `tests/motor_test.c`

(reach and hold, impulse limit, torque 0, stall under load, sleep) and `tests/scene_migration_test.c` cover it.

**Render meshes** (`entities/mesh.h`, `resources/mesh_registry.h`). A 3D body can carry a MESH component (bodies only): a Wavefront OBJ drawn in place of its shape, while its collision pieces stay what it collides, weighs and casts its shadows as, the usual split between a detailed drawn mesh and a simple collision stand-in.

The mesh registry reads OBJ and MTL itself (C standard library only; `v`, `vt`, `vn`, `f` with negative indices, `usemtl`, `mtllib`; `newmtl`, `Kd`, `d`, `map_Kd`), load-once by path like the texture registry, which owns the materials' textures. Faces become triangle fans; a face without normals gets its flat normal; v is flipped to the image's top-down rows.

Each `usemtl` run is a part with its texture and colour. The component holds only the `MeshId` plus `scale` and `offset` (body axes), a `tint`, `y_up` (the file has y up, Blender's OBJ default, so its (x, y, z) is the body's (x, -z, y)) and `forward` (`MeshForward`: the body axis the mesh's front faces, `+x`, `+y`, `-x` or `-y`; the engine's forward is +x, so a new mesh defaults to it). The file's front is taken to land on +y after the y-up swap, and `MeshComponent_FileToBody` (and `MeshComponent_PlacePiece` for following pieces) then turns the mesh a quarter turn about z to face `forward`.

`DrawMeshBody3d` places each triangle with the body's orientation and position, scaling normals by the inverse scale; a selected body shows its collision shape as an outline over the mesh. The COMP MESH card (`mesh_fields.c`, `sm.mesh.*`) edits the file, scale, offset and tint, has a Y UP chip and FIT PIECES TO MESH (see Compound collision pieces).

Saved as `"mesh":{"path","scale","offset","tint","y_up","forward"}` in the body's components (a scene without the key takes the default, `+x`); a file that fails to load drops the component with a warning. An id not yet placed (the loader and factory attach before placing) takes components of either object kind (`EntityRegistry_TargetOf` returns OBJECT), so a body's MESH survives loading. A sample is `resources/models/house.obj`.
**Segmented mesh animation** (rigid parts, as PS1-era models). Each OBJ object or group (`o` / `g`) is a SEGMENT, and parts split on segment as well as material. The rig and clips are in an optional `<name>.anim.json` beside the OBJ (house.obj -> house.anim.json), read with cJSON by the mesh registry: `"segments"` gives a segment its `pivot`

(file axes; default the centre of its own box) and `parent` (loops are broken at load), and each of `"clips"` has a `name`, `length`, `loop` and per-segment `tracks` of keys `{"t", "turn" (degrees about x, y, z, file axes), "move"}`. Turns and moves blend in a straight line between keys (so 0 then 360 is a full spin) and hold before the first and after the last.

`RenderMesh_Pose` gives each segment a rigid pose (turned about its pivot, moved, then its parent's pose applied) that `DrawMeshBody3d` applies before the file-to-body axes, scale and offset. The MESH component plays it: `clip` (an index, saved by name), `time`, `speed` (negative plays backwards) and `playing`;

`MeshAnimationSystem_UpdateWorld3d` advances it with the world's time after the 3D step, so a paused world's animations hold still. A looping clip wraps; one that does not stops at its end, and PLAY starts it over. The COMP MESH card adds Clips (read-only list of names), Clip, Speed and a PLAY chip. **Pieces that follow segments.**

FIT PIECES TO MESH links each piece to the segment it was fitted round (`Body3dPiece.follows_segment` / `segment`, saved as the piece's `"segment"` in the scene file; a piece fitted round the whole mesh follows none). Every frame, running or paused, `MeshAnimationSystem_PlaceWorld3d`

(after the 3D world's update) poses the mesh with `RenderMesh_Pose` and places each linked piece with `MeshComponent_PlacePiece`: its centre goes exactly where the mesh point under it goes, and it turns by the segment's turn in the body's axes (exact for an even mesh scale). The placements live in `Body3d.placements` with `Body3d.placed`;

`Body3d_PiecePose` and `Body3d_BoundingRadius` read them, so collision, ray casts, shadows and outlines use the animated pieces, while the pieces' own offsets and orientations stay the rest shape (saved, edited, used by FIT and the mass properties, which stay those of the rest pose). The geometry editor edits pieces at rest (`Body3d_RestPiecePose`).

A sleeping body whose pieces moved is woken; bodies near a static animated one are woken by the solver's own rules (pressed into, or left with no support). A piece's motion is applied as a placement, not a velocity, so it pushes bodies out of the way without throwing them. The Pieces card's piece line names the segment a piece follows.

The sample house has `walls` and `roof` segments and clips `lift` (the roof rises and spins, looping) and `hop` (the house hops once; the roof follows as its child).

