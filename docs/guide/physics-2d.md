# 2D Physics, Collider Pieces and Height Gate

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

## Collision Pipeline

`World2d_Update` splits collision handling into DETECT and SOLVE (`src/engine/world/world2d.c`, `world2d_physics.c`, `world2d_contacts.c`; the pure solver's data and per-contact code is `include/world/contact_cache.h`, its per-frame passes (solve order, warm start, velocity and position iterations, warm table) are `src/engine/world/world2d_contact_solver.c`, and the wake passes

of `include/world/sleep_wake.h` are `src/engine/world/world2d_sleep_wake.c`):

1. `World2d_PhysicsJob` integrates, refreshes bounds and fills the occupancy store.
2. DETECT: `World2d_DetectContainerContacts`, `DetectSolidCellContacts` and `World2d_DetectPair` run the gates, SAT, sensor callbacks and collision markers once per contact, and write one cached contact each (`ContactCache`). Nothing is pushed here. A projectile pair is classified by `DamageSystem_QueuePair`, which queues a `HitEvent` on `World2d.hit_events`
   (an owner overlap is IGNORED: no contact at all).
3. DAMAGE: `World2d_ResolveSleepWakes` runs first (its late detection can queue hits too), then `DamageSystem_Update` drains `hit_events` immediately before the solve. Events whose source was already consumed are skipped.
4. SOLVE: `World2d_SolveContacts` sorts contacts bottom-up, warm starts from last frame's impulses (matched by `ContactKey_*`), runs K sequential-impulse velocity iterations with accumulated clamped normal impulses and Coulomb friction, then a separate NGS position phase that moves bodies without changing velocity.
   Container and solid-cell contacts use the solver's immovable body slot 0. Only the container snaps to full depth; solid cells are ordinary soft static contacts. `ApplySolverResults` is the only place entities are written, and sleepers wake only on a real impulse.
5. `World2d_ClampBodiesToContainer` (centre safety net), then `RecoverEntitiesFromAbsentCells`.

Tunables live in `ContactSolverConfig` (`ContactSolverConfig_Default()`); `PROF_PAIRS` times detection and `PROF_SOLVE` the solve.

### Height gate (2.5D collisions)

Collision stays 2D on the footprint polygons. Each body also has a height: `Body2d.z` (base above the ground, >= 0) and `vz` (vertical speed). A body spans `[z, z + visual height]`, where the visual height is its extrusion height, else its upright sprite's `size.y`, else 0.

`World2d_DetectPair` rejects a pair whose spans do not overlap, before SAT and every gameplay hook (sensors, damage, sleep carry), so a pair apart in height is as if it never met. Ends count as touching, so bodies on the ground (`z = 0`, the default) always overlap and existing scenes behave exactly as before. Container walls and solid cells are full height.

**Motion.** `Body2d_Integrate` integrates an airborne body's height (`IntegrateHeight`) under the world's `height_gravity` (default `BODY2D_HEIGHT_GRAVITY`, 9.8), separate from the world's in-plane `gravity`. Each body's `gravity_scale`

(default 1) multiplies both: 0 ignores gravity (a balloon, or a dart that flies flat from an elevated launcher), 0.5 floats, negative pulls the other way. World Manager PROPS shows them as one vector3 Gravity (x, y, z) for 2D and 3D worlds alike (see the World Manager notes under 3D worlds); PHYS shows Grav. scale. Saved as the world's `height_gravity`

(absent in older files: 9.8) and the entity's `gravity_scale` (written only when not 1). Prefab `physics` and projectile templates take an optional `gravity_scale`. Reaching `z = 0` stops the vertical motion and sets the transient `ENTITY_STATUS_FLAG_LANDED` for that step; an airborne body never falls asleep. Pinned and static bodies do not move in height.

**Arcing shots.** `LauncherComponent.elevation` (radians, 0 to `LAUNCHER_MAX_ELEVATION`; prefab key `elevation_degrees`, scene key `elevation`) splits the launch speed into `ground = v cos(e)` along the aim and `vz = v sin(e)`. A projectile that lands is consumed by `ProjectileSystem_Update` through `DamageSystem_ConsumeSource`, the same rule as a hit or an expiry.

`mortar_0` is a static launcher firing bolts at 45 degrees (about 6.5 units of range at the default energy).

**Drawing.** An airborne body (`z > 0`) draws its footprint as a translucent shadow on the ground, then its polygon or sprite raised by `z`: `MatrixRaise_3x3` with `HeightColumnForDrawing`, which is the camera's height column under a tilted camera and straight up the screen under a flat one.

Every airborne body (any kind: polygon, flat or standing sprite, building) joins the depth-sorted queue with the standing sprites and buildings (`EntityDrawItem` in `world_renderer.c`), so it draws over the ground and in depth order with them; top-down, equal depths sort by height.

View culling widens by the body's top height (`z` plus a building's height), so a raised body whose footprint is just off-screen still draws. The collider, gizmos and selection highlight stay on the ground, where physics tests them. The standing-sprite and extrusion picker test the raised shape; a flat raised body is picked by its footprint.

**Editing and saving.** PHYS shows Velocity as one vector3 (x, y and the vertical speed `vz`) and the Transform card shows Position as one vector3 (the anchor x, y and the height `z`), all editable (the `sm.entity.vel` and `sm.entity.pos` bindings in `entity_fields.c` compose and split the two body members); setting a height drops the body unless it is pinned or static.

LAUNCHER shows Elevation in degrees (clamped 0 to `LAUNCHER_MAX_ELEVATION`). The scene file writes `z` and `vz` only for a body off the ground or moving vertically; older files read them as 0.

**2D collider pieces and how they are fitted** (`physics/collider2d.h`, `collider2d.c`; `math/geometry.c`). A 2D body's `Collider2d` holds 1 .. `COLLIDER2D_MAX_PIECES` (16) pieces inline, its own limit in `physics/collider_limits.h` (3D keeps `MAX_COLLIDER_PIECES` / `BODY3D_MAX_PIECES` = 8;

`COLLIDER_MAX_PIECES_ANY` sizes the shared COLLIDER card's 16 piece chips, shown up to the selection's piece count). `Collider2d` is 1312 bytes (912 with 8 pieces); scene and prefab files store the pieces as before, so files with up to 8 pieces load unchanged and up to 16 save and load.

While the collider follows the outline, `Collider2d_FitToOutline` fits it with no shape-specific code: a convex outline is one piece; a concave one uses, in order, the EXACT decomposition when it fits in 16 pieces, else the centre-wedge fit, else the outline's convex hull.

The exact one, `Polygon_ConvexDecompose`, cuts along interior diagonals and keeps the better (fewer pieces; a tie keeps Hertel-Mehlhorn) of Hertel-Mehlhorn (ear-clipping triangulation, neighbouring triangles merged while convex) and the chain cut (repeatedly cut off the run of corners between two neighbouring reflex corners when it is a convex piece holding no other corner,

then Hertel-Mehlhorn on what is left). The chain cut gives a toothed or bladed outline one hub piece plus one piece per tooth or blade with no overfill, where the greedy triangle merge leaves about two pieces per tooth. `Polygon_ConvexDecomposeFromCentre`

(only for an outline star-shaped from the body's anchor: one wedge (anchor + edge) per edge, neighbouring wedges merged while the hull of the run adds at most `POLYGON_WEDGE_OVERFILL` (2%) of the run's area, or `POLYGON_WEDGE_SLIVER_OVERFILL` (10%) when an end wedge is no larger than `POLYGON_WEDGE_SLIVER_AREA`

(10%) of the rest; the start round the ring with the fewest pieces wins) saves the hub piece, but its overfill partly fills the gaps between teeth, so it is used only when the exact fit is over the cap. A gear of 3 .. 15 teeth is hub + one piece per tooth (4 .. 16 pieces, exact).

A 16-tooth gear needs 17 and its wedges do not merge within 2% (32 wedges), so it gets the convex hull (about 20% overfill: it collides as a disc); one piece per tooth there needs `COLLIDER2D_MAX_PIECES` of 17 or more. A rotor of 2 .. 10 blades is hub + one piece per blade (2 blades: 3 pieces), exact.

Before the chain cut, the wedge fit won on fewer pieces: rotors were one piece per blade with 3 .. 7.3% overfill in the hub notches. Convex outlines and outlines not star-shaped from the anchor (an L, U or C) never reach the wedge fit.

`tests/collider2d_fit_test.c` checks rotors 2 .. 10, the gear outline (winding, no self-crossing, tooth = gap at the pitch circle, flank angle, root land, clearance) and its fit for 3 .. 16 teeth, the 2D prefab shapes, L / U / C against `Polygon_ConvexDecompose` and save / load of 3, 8, 12 and 16 pieces.

### Polygon hit-boxes (authored vertices)

The role, capability, constraint, launcher-aim, damage-type and relation-type name tables (via `common/flag_names.h`) are in `src/engine/entities/entity_flag_names.c`, declared in `prefab_json.h`.

The extruded-polygon renderer (`DrawExtrudedProfile`, `ExtrudedProfileHitTest`, `ExtrusionTexCoords_*`, `DrawPolygonOutline`, `AddEmissiveMask`) is `src/engine/system/draw_extrusion.c`, declared in `draw_primitives.h` with the flat primitives of `draw_primitives.c`.

One schema and one parser (`ParsePrefabPolygon` in `entity_prefab_loader.c`, declared in `prefab_json.h`) serve both prefabs and projectile templates:

```json
"shape": { "type": "polygon", "vertices": [[0.25, 0.0], [0.0, 0.06], [-0.25, 0.03], [-0.25, -0.03], [0.0, -0.06]] }
```

- **Where.** Projectile template: the top-level `"shape"` (beside `triangle_equilateral`; `radius` is not used). Prefab: an optional `"shape"` object INSIDE `components.physics`. When it is present, `width` and `height` are optional and ignored (they are set from the vertex bounds, which the detail strip shows).
  When it is absent the prefab is read exactly as before, so every existing prefab is unchanged. Only the plain `standard` entity path honours it: a polygon prefab that also has a `portal`, `rotor` or `gear` block is rejected with a warning (those build their own geometry).
- **Local space.** Vertices are world units relative to the entity anchor and unrotated. `+x` is basis u (the entity's forward, the same direction as a sprite texture's forward), `+y` is basis v. The entity's transform and rotation place them in the world, so nothing is baked in world space. Examples: `src/engine/projectiles/dart.json`, `src/engine/prefabs/2d_hex_wedge.json`.
- **Clean-up at load** (`Polygon_BuildHitbox` in `math/geometry.c`). The points are checked for finite values, then replaced by their convex hull (Andrew's monotone chain), which also winds them counter-clockwise (the engine's box and primitive convention) and removes duplicate and collinear points.
  SAT collision needs convex shapes, so a CONCAVE (or self-crossing) input logs a warning and is replaced by its convex hull. Between 3 and `MAX_SHAPE_VERTICES` (64) points are accepted as input, so the result has 3 to 64.
- **Re-centring.** The vertices are then shifted so the polygon's AREA centroid is the anchor. The anchor is therefore the centre of mass, so the body rotates about its centre and the moment of inertia (computed from the vertices by `Body2d_MomentOfInertia`, exact for a uniform-density convex polygon about the origin) is correct.
  A `sprite` offset is shifted by the same amount (`offset - centroid_shift`, prefab and template alike) so the art stays aligned with the shape. A sprite at offset `[0, 0]` on an off-centre polygon therefore moves with the shape, and an authored offset is relative to the AUTHORED origin.
- **Derived values.** The spatial-map bounds and `Projectile_DefaultMuzzleDistance` come from the vertices through the normal bounds update. A template sprite with no `size` defaults to the vertex bounds (`PolygonShape_Size`) instead of `2 * radius`. Mass is authored (not derived from the area).
- **Invalid data.** Fewer than 3 or more than 64 points, a vertex that is not a finite `[x, y]` pair, fewer than 3 distinct points after clean-up or zero area (all collinear) log a warning and the shape is rejected.
  A template is then SKIPPED and a prefab is REJECTED (its file does not load), matching each loader's rule for other invalid required data; neither falls back to a default shape. A concave shape is not an error (hull plus a warning).
- **Storage.** The cleaned polygon is a fixed inline `PolygonShape` (`count`, `vertices[64]`, `centroid_shift`) in `Body2dParams.hitbox` (so `EntityCreateParams` stays copyable by value, with no heap) and `ProjectileDefinition.hitbox` (about 520 bytes per template).
  `SpawnProjectile` and `StandardEntity_Create` copy it into the entity's own `surface_vectors` array with `CreateSurface_FromPolygon`; the entity owns that array like any other shape. Firing does no JSON or hull work.
- **Hull helper.** `ConvexHull_2d` and `ConvexHull_2dWith` (`math/geometry.c`) are the single monotone-chain implementation (one private core, two tolerance/limit sets); the SAT rotor hull (`world2d_physics.c`), the hull gizmo (`world_renderer.c`) and `body3d.c` call it instead of private copies. `Polygon_Moments` (same file) gives the polygon area integrals `body3d.c` uses for hull inertia.
- **Shared 2D/3D steps (R2).** Outline width limits (`OUTLINE_DEFAULT_LINE_WIDTH`, `OUTLINE_MAX_LINE_WIDTH`) live in `physics/collider_limits.h`, so `body3d.c` no longer includes `body2d.h`. Matter edits share `MatterBreak_GridToSettle`, `MatterBreak_DropMatter`, `MatterBreak_SwapGrid` / `MatterBreak_FinishSwap` (`matter_break.c`) and `MatterDebris_SettlePending`
  (`matter_debris.c`); `matter_body2d.c` and `matter_body3d.c` call them in the same order (`Resample2d` stays separate: it rounds differently). The COLLIDER card's chosen piece is one index in `panel_shared.c` (`PanelShared_ChosenPiece` / `ChoosePiece` / `ChoosePieceAfterRemove` / `PieceText`), used by `collider2d_fields.c` and `body3d_fields.c`.
  The raylib backends share `render_batch_raylib.h` (`RenderBatch_Compile`, `_Unload`, `_BuildVertexArray`, `_UploadSceneLight`) for the three batched shader loaders and the lit-solid lighting upload.
- **Editor note.** The geometry editor can still drag a vertex of a polygon into a concave shape (and re-centres to the bounds centre, not the centroid); SAT assumes convexity, so such an edit is unsupported.
**Spawned projectiles** store `template_id` in `ProjectileComponent`, shown read-only as "Template" (its name) on the COMP PROJECTILE card. The COMP LAUNCHER card keeps the editable integer "Template" and adds a read-only "Template name".

**Behaviour still needs code.** Data only describes stats, shape, colours and flags. Explosive, homing and piercing projectiles are future components (not implemented); a template cannot invent them. A hot-reload hotkey that re-reads the folder is a possible later addition (NOT implemented); it would have to keep ids stable for projectiles already in flight.

The JSON helpers (`ReadPrefabFloat`, `ReadPrefabFloatMember`, `ReadEntityRoles`, `CopyLowercase`, `ParsePrefabSprite`) are shared with the prefab loader through `entities/prefab_json.h`.

