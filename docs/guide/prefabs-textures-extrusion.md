# Prefabs, Textures and Extrusion

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

### Prefab kinds, body prefabs and SAVE AS PREFAB
**Every prefab is made for one kind of world, and its name says which.** `2d_*.json` is an entity prefab (a 2D body, `components` block) for 2D worlds; `3d_*.json` is a body prefab (a 3D body record) for 3D worlds. `InitEntityCatalogue` refuses a file whose prefix does not match what it holds, or that has neither prefix, with a logged reason (`Catalogue_PrefixOf`, `Catalogue_GetWorldKind` in `entities/entity_catalogue.h`).
A 2D prefab may still carry an extrusion (a 2.5D look in a 2D world, such as `2d_building`), but it is never turned into a 3D body when spawned. The shipped 3D shapes (`3d_box`, `3d_cone`, `3d_sphere` and the rest) are body records: tapers and domes are one convex piece listed by its corners, spheres a `sphere` shape, prisms a `hull`.
**Spawning** (`world/world_spawn.h`, `CMD_SPAWN_PREFAB` and `CMD_CREATE_ENTITY`): the spawn tool, the create menu and paste all place into the world under the pointer (`WorldSystem_ResolveWorldAtPixel`, the world a click there selects in), at the pointer. A `3d_` prefab stands on a 3D world's floor (`SceneBodyPrefab_Spawn`); a `2d_` prefab or a create-menu item goes in a 2D world (`EntityFactory_Spawn`). A prefab over a world of the other kind is refused with a status line ("3D prefabs go in 3D worlds", "2D bodies go in 2D worlds"), as is a point with no room.

A prefab file with a top-level `"body"` object (and no `components`) is a 3D body prefab: `{"schema_version":1,"prefab_id":"3d_x","body":{<scene body record>}}`, the record `scene_body3d_codec.c` writes for a body in a scene (`SceneBodyPrefab_Validate` / `Spawn` / `Save` / `SaveBody` in `persistence/scene_body_prefab.h`).

The Entity Manager PHYS view has a Prefab card (`prefab_fields.c`, bindings `sm.prefab.name`): SAVE AS PREFAB writes the selected 3D body as `3d_<name>.json` (pose, motion and sleep reset; projectile components left out) or the selected 2D body as `2d_<name>.json`

(`EntityPrefab_SaveEntity` in `entity_prefab_writer.c`: polygon footprint, mass, restitution, friction, gravity scale, line width, emissive, flags, extrusion and textures; sprite, health, light and launcher are not saved; portal, rotor and gear entities are refused). The name is lower-cased, spaces become `_`, and the `2d_` / `3d_` prefix is added automatically.

Files go to `PREFAB_DIR` (the source tree in Debug builds, so they survive the build copy), an existing id asks to OVERWRITE first, then `Catalogue_Reload()` lists the file and the spawn tool selects it. Not available on Web.

```json
{ "flags": { "roles": ["wall"], "constraints": ["static"], "selectable": false } }
```

### Sprite and textures components

A `SpriteComponent` (`entities/sprite.h`) is a standalone image drawn in its own rectangle (`size`, `offset`, optional `upright` billboard) INSTEAD of the polygon. Its texture is optional: with none the entity keeps drawing its polygon, and `SpriteComponent_HasTexture` is the single test drawing, culling, picking and the upright collision height use.

Prefab `sprite` block / scene `sprite` body: `texture_path` (prefab) or `texture` (scene), `size`, `offset`, `tint`, `upright`. COMP SPRITE: Texture path (empty clears it; a path that does not load is refused), UPRIGHT, Size and Offset. Adding SPRITE attaches a blank sprite sized to the entity's bounds.

A `TexturesComponent` (`entities/textures.h`, `ENTITY_COMPONENT_TEXTURES`) textures the entity's own surfaces. It holds up to `TEXTURES_MAX_SLOTS` (4) slots inline (a fixed array and a count, so it stays a plain struct copied byte for byte). Each slot has a texture, tint, `mapping` and `tile_size`, and covers surfaces: `TOP`

(the footprint polygon: a roof or a flat face), `ALL WALLS`, and specific walls as a 64-bit mask (wall *i* is footprint edge *i*, vertex *i* to *i + 1*; `MAX_SHAPE_VERTICES` is 64). Surfaces are derived from the footprint, so no face list is stored. `Textures_SlotForSurface` resolves a surface: the LAST covering slot wins.

A winning slot with a texture textures the surface (coloured by its `tint`); one with no texture paints it in its `colour` (alpha 0 = none); a surface with no covering slot, or whose slot has neither, keeps the entity's fill colour.

So the entity's `fill_colour` / `line_colour` are its base look, which every entity has for free, and a TEXTURES component overrides surfaces on top of it (per-face colours are untextured slots). Removing a footprint vertex would shift later wall numbers; nothing removes vertices today.

Mappings: **STRETCH** (one copy over a flat face's local bounds, or one per wall), **TILE** (every `tile_size` world units: from the corner of the local bounds on a flat face; along the perimeter and up from the ground on walls, so tiles continue round corners) and **WRAP**

(walls: one copy once round the whole perimeter and up the full height, seam at the first vertex; a flat face maps as STRETCH). Textures are fixed to the body (coordinates come from LOCAL vertices), so they move and turn with it.

Drawing: a flat textured TOP goes through `DrawTexturedPolygonInWorld` (ear-clipped by `Polygon_Triangulate`, shared with the plain fill; each triangle subdivided under a tilted camera; out through `Gfx2d_DrawTexturedTriangle`), with the outline on top and transparent texels showing what is beneath.

On an extruded entity under a tilted camera each wall resolves its own slot (`DrawExtrudedWalls` takes one optional `ExtrusionTexture` per wall), is projected as a grid of points at their own heights, and its tint is darkened by the same sun shade as a plain wall; the roof is TOP drawn with the raised matrix. A sprite with a texture replaces the whole body, textures included.

Selecting an entity that has TEXTURES labels each wall with its number (half way up the wall on a building under a tilted camera).

Scene `textures` body and prefab `components.textures` (the older key `material` is still read): `{ "slots": [ { "texture" (scene) / "texture_path" (prefab), "mapping", "tile_size", "tint", "colour", "top", "all_walls", "walls": [0, 2] } ] }`; every key is optional and `top` / `all_walls` default to true.

A slot texture that fails to load keeps the slot without one (warned); a fifth slot is dropped (scene, warned) or rejects the prefab. A sprite saved with the old `"mode": "fill"` loads as a one-slot textures component covering TOP and ALL WALLS.

COMP shows a LOOK section first for every entity (Fill and Line, the base colours, and Line width: the outline width in screen pixels, `Body2d.line_width`, 0 = no outline, up to `BODY2D_MAX_LINE_WIDTH` = 8, default 1; the scene file writes `"line_width"` only when it is not 1). **Emissive**

(`Body2d.emissive`, 0 to `BODY2D_MAX_EMISSIVE` = 2, default 0): how brightly the body glows whatever the light. Above 0 the body is drawn unshaded in its own colours (`SceneLight_Unlit`: no sun, darkness or point lights) and kept out of the darkness at that brightness (light map masks:

`AddEmissiveMask` for the top or roof, triangulated; the walls through `ExtrusionLook.emissive`), 1 = its own colours, 2 = twice as bright, which bloom spreads. It lights nothing else: as in standard engines, the light component illuminates and the look emits, so a lamp is both (the shipped `2d_lamp` prefab has `"emissive": 1.5` and a point light).

Saved as `"emissive"` only when set; prefabs may set a top-level `"emissive"` (0 to 2). Sprites are not masked yet. Prefabs may set a top-level `"line_width"`

(0 to 8; out of range rejects the prefab; the shipped prefabs use 2), carried as `Body2dParams.has_line_width` / `line_width` and applied in `entity_factory.c`; projectile templates take the same key (invalid warns and keeps 1).

The width applies to the top and roof outlines and to an extruded solid's silhouette and creases; shadows, debug gizmos and the Geometry Edit wireframe stay 1 px.

The authored width is the width at the reference scale (zoom 1, at the camera focus); on screen it scales with how large the entity is drawn (`EntityLineWidthOnScreen` in `world_renderer.c`, using `ScreenScaleAtPoint` from `draw_primitives.h` at the entity's anchor: the same pixels-per-unit measure that sizes standing sprites, so zoom, world scale and perspective depth all

count, but ground foreshortening does not), clamped to at most `LINE_WIDTH_MAX_GROWTH` (2) times the authored width and at least the Min line graphics option (1 px by default).

Outlines use round joins (`Gfx2d_DrawJoinedLine` / `DrawTransformedJoinedLine`: a dot as wide as the line at each end, from `GFX_ROUND_JOIN_MIN_WIDTH` = 1.5 px up), so thick edges meet without the open wedge a flat-ended line leaves at a corner, including where the roof outline meets the wall edges.

Colour fields take `#RRGGBB`, `#RRGGBBAA` or a palette name (`Colour_ParseText` in `colour/colour.h`: ink, parchment, olive, terracotta, teal, axis_x, axis_y, light_grey, grey); prefabs and projectile templates accept the same strings.

Generated textures: a texture path starting with `@` is made by the texture registry instead of read from a file, so any textures slot, sprite or tile can use it and it saves by name. `@grain`

(or `@grain:<amount 0..1>`, default 0.25) is a 64 x 64 tiling white texture with darker speckle, point-filtered and repeated: with a tint it gives a grainy surface of that colour that is fixed to the surface (texture grain, chosen per entity, unlike the style's screen grain); with TILE mapping one grain is `tile_size / 64` world units.

COMP TEXTURES: one card per slot (Texture, Colour (empty = none), Tint, STRETCH / TILE / WRAP, Tile size, TOP / ALL WALLS, Walls such as `0, 2-3`) with REMOVE, and + ADD SLOT; they edit the primary entity only. Adding TEXTURES attaches one blank slot covering TOP and ALL WALLS.

### Extrusion component (buildings)

An `ExtrusionComponent` (`entities/extrusion.h`, `ENTITY_COMPONENT_EXTRUSION`) gives a polygon entity a visual `height` in world units. It is purely visual: the collider, spatial map and everything else stay the flat footprint, and the height gate uses `height`. Under a flat top-down camera the entity draws as it always did.

Under a tilted (projective) camera `DrawBodies2d` queues it with the standing sprites and draws it as a solid in depth order.

**Profiles.** The solid is a stack of RINGS (`Extrusion_BuildRings`): each ring is the footprint scaled about its area centroid and lifted to a height, faces join each ring to the next along every footprint edge, and the top ring (when it has any size) is the roof. A `profile` preset generates the rings: **BOX** (straight walls; older files and prefabs), **TAPER**

(straight sloping walls to the footprint scaled by `top_scale`, 0 .. 1; 0 is a pyramid or cone), **DOME** (a quarter circle closing to a point) and **SPHERE** (a half circle from a point on the ground to a point at the top). Curved profiles use `segments` bands (2 .. 12, default 6).

On a round footprint (a many-sided polygon) domes and spheres look round; on a square one they are square.

**Drawing.** `DrawExtrudedProfile` builds the ring mesh, culls back faces (a face is front-facing when its screen winding matches the ground footprint's, which always faces the camera) and draws the rest far to near, which is exact for a convex solid.

Each face is shaded from its 3D normal: a vertical face gets the wall shade (the light's ambient, plus strength when it faces the sun), an upward face blends toward the plain fill colour, so an unlit scene shows no shading.

After the faces, the silhouette is outlined in the line colour, plus every crease of a straight-sided solid (a curved solid's inner edges are not outlined); drawing the lines last stops nearer faces breaking them into dashes.

With Geometry Edit on, the selected solid also shows its full ring mesh as a cyan wireframe (`DrawExtrudedProfileWireframe`, gated by `GeometryEditor_ShowsWireframe`), separate from its line colour. Slot textures follow the profile: u along the ground perimeter, v along the profile's arc length. The roof is the top ring drawn with the matrix raised to its height.

`ExtrudedProfileHitTest` picks exactly the drawn shape (roof and front faces). Limits: there is no depth buffer, so two solids that interpenetrate overlap in draw order instead of cutting into each other; concave footprints can show a back wall through a front notch.

The camera lifts a point with a `height column` (`Camera_GetHeightColumn` in view units, scaled per world by `ResolveWorldHeightColumn`): a point of height h projects from `M * (x, y, 1) + h * column` followed by the usual divide, so raising a whole ring is just adding `h * column` to the matrix's translation column (`MatrixRaise_3x3`).

An entity with a textured sprite keeps drawing its sprite; extrusion applies to entities drawn as their polygon.

Prefab: `{ "components": { "extrusion": { "height": 2.5, "profile": "dome", "segments": 8 } } }` (positive, finite height; optional `profile` box / taper / dome / sphere, `top_scale` 0 .. 1, `segments` 2 .. 12). The scene file writes the same keys.

COMP view: an EXTRUSION section with BOX / TAPER / DOME / SPHERE chips, Height, Top scale and Segments (a new extrusion is a one-unit BOX). Selecting an entity with TEXTURES labels its walls half way up the solid, pulled in to the profile there.

### Texture folder and pickers

The game's textures live in `src/resources/textures/` (copied to `resources/textures/` beside the exe with the rest of `resources/`; `mecha.png` stays in `resources/` because it is the UI bitmap font, not a texture). Every Texture field (a TEXTURES slot, the SPRITE card, the Matter card's Look) is a dropdown button, not a text field: its list (`resources/texture_catalogue.h`) is "none", the generated textures (`@grain`, `@cell:edge`, `@cell:bevel`, `@cell:dot`, `@cell:plain`) and every `.png` or `.jpg` in that folder, up to 32. The folder is read again each time a list opens, so a dropped-in file appears without a restart. A component still stores the registry's load path (`resources/textures/smiley.png`), so scenes and prefabs are unchanged in shape. A path written before the move (`resources/smiley.png`) still loads: `TextureRegistry_LoadOrGet` uses `resources/textures/<file>` when the old file is gone, and a re-save writes the new path.
