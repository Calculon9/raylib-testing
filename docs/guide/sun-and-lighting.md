# Suns, Lights and Shadows

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**Sun shadows (3D view)** (`world/sun_shadow.h`, `sun_shadow.c`; `UniverseRenderer3d_RenderSunShadow` in `world_renderer3d.c`; `Gfx3d_BeginSunShadow` / `EndSunShadow` / `InSunShadow` / `SetSunShadow` in `gfx3d.h`).

One orthographic depth map (2048 x 2048, `sun_depth.vs` / `.fs`, its own framebuffer made on first use in `gfx3d_raylib.c`) is rendered each frame by `DrawUniverseShadows`, BEFORE the clip and the post-process layer begin, from the Sun that lights the world under the camera focus (its own Sun, else the nearest ancestor's, so a Sun added to a nested world keeps its shadows while

that world is in view; the root world's when the focus is over none). A Sun's identity is the id of the world that carries it (`Lighting_FindSunWorldId`), so removing and re-adding a Sun on the same world keeps it, heading tilted up by the elevation.

Casters are the colour pass's own routines run with a depth-only shader, so what casts is what is drawn: extruded entities (walls and roof), airborne flat entities, airborne sprite entities (their footprint at their height), 3D-world blocks and every 3D body (prism, sphere, convex piece, mesh).

Billboards, 3D-body sprites, grounded flat or sprite entities, ground tiles of a world at or below the ground, lines and a hidden played body cast nothing. The floor of a raised 3D world (origin z above `SUN_SHADOW_MIN_HEIGHT`) does cast: the ground under it is shaded, and a body standing on it no longer throws a second shadow through it.

Receivers are the ground, walls, roofs, bodies and meshes of every world that resolves to the same Sun (the same carrying world) and is placed by translation (a z translation too, so a raised or sunken 3D world shares) plus a uniform scale (`SunShadow_PlacementShares`); a rotated, mirrored or stretched nested world, a 3D world whose z scale differs from its xy scale, or one

with its own sun, gets no sun shadow and keeps the old straight-down drop shadows (`DrawDropShadows3d`, drawn only where the sun shadow does not apply).

The view is fitted by `SunShadow_Fit` to the visible ground clipped to a square of 128 units round the camera focus and the scene's tallest solid in root units (each sharing world's `origin_z` plus its local height times its scale, rounded up to 8 units, capped at `SUN_SHADOW_MAX_HEIGHT` = 256, so casters of a very high world lose their shadows) and its lowest floor (the lowest

`origin_z` below the ground, rounded down to 8 units: `SunShadow_Fit` takes a `min_height` so the depth range and the up extents cover z below 0); the texel comes from a fixed ladder (0.0625 x 2^(k/4) root units) and the map origin snaps to whole texels, so panning, orbiting and small zooms never make an edge swim. In `lit_solid.fs` (only when `uSunShadow` is 1)

`SunVisibility` compares the four map texels round the point (2 x 2 bilinear) with a depth bias scaled by the surface's slope to the light plus, on walls, a horizontal normal offset (acne and peter-panning). A shadow removes the sun's direct share only: shade goes back to ambient, never below it, and point lights are untouched (point-light ground shadows are unchanged).

It is applied before the cel band snap, so with cel bands a shadow is a whole step. No map is rendered with no sun, at 8 degrees elevation or below, with nothing standing up, or when the map or its shader is unavailable (a warning is logged once; F5 reloads the shaders). A driver that will not complete a depth-only framebuffer gets an unused colour attachment too (logged once).

`SunShadow_Verify` logs a start-up ray test (`SUN SHADOW: ...`). The 2D view never sets the new uniforms, so it is unchanged.

### Sun and light components

A `SunComponent` (`entities/sun.h`, `ENTITY_COMPONENT_SUN`) is a world's directional light that shades the walls of extruded buildings. It is a WORLD component (`EntityComponent_AppliesTo`): carried by a world (root or nested, 2D or 3D) like AMBIENCE, at most one per world, never by an entity or a body. Fields: `heading`

(direction TOWARD the sun in world space, radians counter-clockwise from +x; the COMP field is in degrees), `elevation`, `strength` (extra brightness 0 to 1 for a wall facing the sun) and `ambient` (brightness 0 to 1 for a wall facing away). A sun has no colour: the shaders never read one.

A wall's brightness is `ambient + strength * max(0, n . toward_sun)`, applied to the entity's fill colour; the roof stays the plain fill colour in the 2D view. **Elevation**

(radians 0 to pi/2 in scenes under `"elevation"`, the World Manager field in degrees, between Heading and Strength) is the sun's height above the horizon and affects the 3D view only (`SceneLight.sun_elevation`; the 2D view and `UniverseRenderer3d_DrawBodies` force `SCENE_SUN_OVERHEAD`).

In the 3D view an upward face (roof, ground) has sun brightness `mix(ambient, 1, sin(elevation))`, so it is ambient at the horizon and full overhead; walls keep the rule above. A new sun (COMP ADD, the default sun) starts at 50 degrees; a pre-elevation scene is migrated to 90 degrees, which reproduces the earlier 3D shading exactly.

Elevation 8 degrees or below, or no sun, casts no shadow (see "Sun shadows" in the 3D view section).

**Which sun applies.** `Lighting_ResolveForWorld` (`world/lighting.h`) returns the Sun of the world itself, else of the nearest ancestor world, else NONE (`SceneLight_Unlit`: ambient 1 and strength 0, so every wall keeps the plain fill colour like the roof and the scene shows no lighting effects).

The walk (`FindSun` in `lighting.c`) does one `EntityRegistry_GetSun` per world up the parent chain, with no copying, and `Lighting_FindSunWorldId` returns the id of the carrying world (the sun's identity, used to share one sun-shadow map between worlds). Removing a world's Sun leaves it to its ancestor's; deleting a world takes its Sun with it.

It runs once per world per draw and hands the renderer a `SceneLight`; the renderer never reads components.

**The default sun.** `InitUniverseSystem` calls `AttachDefaultSun`, which attaches a Sun to the root world (heading -123.7 degrees, elevation 50 degrees, strength 0.45, ambient 0.55), so a new scene starts with an editable light. There is no `sun_0` prefab and no sun entity.

A scene loaded from a file brings its own Sun (the codec saves `"sun"` like any world component, and the root's previous components are removed first, the default sun included) or none; a scene with none is unlit.

The editor draws the heading as an arrow from the middle of the context world's grid (`DrawSunHeadingArrow`, once per frame, only when that world carries a Sun itself).

A prefab `"light"` block describes a point light only; the keys `heading_degrees`, `elevation_degrees`, `strength` and `ambient`, or a `"type"` other than `"point"`, reject the prefab (a sun is a world component, not a prefab).

COMP view: the World Manager's COMP tab lists SUN and AMBIENCE cards for the shown world; the SUN card has Heading, Elevation, Strength and Ambient fields. ADD and REMOVE are commands and undo like any component.

**Point lights and darkness.** A `LightComponent` (`entities/light.h`, `ENTITY_COMPONENT_LIGHT`) is a point light only, carried by an entity or a 3D body, never by a world, with `colour`, `radius` (world units of its world, up to `LIGHT_RADIUS_MAX`) and `intensity` (0 to `LIGHT_INTENSITY_MAX`). **Falloff:** `falloff`

(0 to `LIGHT_FALLOFF_MAX`, 1) shapes how the light fades from its centre to its radius: 0 is the straight line 1 - t (t = distance / radius), 1 is the soft curve (1 - t^2)^2 with a rounded core that eases to zero at the radius, and values between blend the two (`Lighting_FalloffReach`; the lit-solid shader `LightReach` is the same rule, and it travels in the `w` of

`uLightColours`). The 2D light map's pool follows it too (`DrawPointLight` uses one ring for 0 and four for a soft curve). A new light starts at 0.5; a saved light without the key loads as 0, so old scenes look as they did.

Scenes save `"colour"`, `"radius"`, `"intensity"`, `"anchor"`, `"height"` and, when not 0, `"falloff"`; an older file's `"type"` and sun keys on a light are ignored (the schema 2 to 3 migration moves suns onto their worlds). **Height:** a point light also has an `anchor`

**Spot lights.** A light with a `cone_angle` above 0 (half-angle, radians, up to pi / 2) is a spot light: it shines only inside a cone and 0 stays a point light. `cone_softness` (0 to 1, default 0.3) is the share of the angle, from the outer edge in, over which it fades; `heading` and `pitch` aim it in the carrying entity's own axes (x forward, y left, z up; default pitch -pi / 2, straight down), so a 3D body turns it with the body. A spot keeps the point light's radius, falloff, height and shadows (it reuses the point-shadow atlas, with no map of its own). `LightCone_Factor` (`light.c`) is the one rule: 0 at or beyond the outer cosine, 1 inside the inner, a smoothstep between; `LightReach` in `lit_solid.fs` (uniforms `uLightDirs` / `uLightCones`) and the 2D pool (`DrawSpotLight` in `universe_renderer.c`, a polar grid of per-vertex brightness, so its edge is slightly soft) both apply it. Scenes save `"cone_angle"`, `"cone_softness"`, `"heading"` and `"pitch"` only for a spot (read as optional); prefabs use `"cone_angle_degrees"`, `"heading_degrees"`, `"pitch_degrees"` and `"cone_softness"`. The COMP view has Cone angle, Cone softness, Heading and Pitch fields (degrees); a selected 2D spot shows the part of its reach circle inside the cone (the 3D view has no light gizmo). Test: `tests/light_cone_test.c`.

(BASE / MIDDLE / TOP: 0, half or all of its entity's extrusion height; 0 without an extrusion) and a `height_offset` (world units, up to `LIGHT_HEIGHT_OFFSET_MAX` either way), saved as `"anchor"` and `"height"` (absent: BASE, 0, a light on the ground as before).

`Lighting_PointLightHeight` is the one rule: entity z + anchor + offset, never below the ground, so a projectile's light rides its arc and a TOP light follows a lamp post's height. It sets `ScenePointLight.height`

(the shader's `uLights[i].w`, so walls are lit from the light's real position), the ground pool (`DrawPointLight`: reach falls with the 3D distance, so a raised light's pool is sqrt(r^2 - h^2) across and dimmer, and none once h >= r), the shadows and the editor mark (the reach circle where the light meets the ground, plus a line up to the light).

An entity is not lit by its own light (`SceneLight_WithoutPointLight` in `DrawEntityBody`; `ScenePointLight.entity_id`). COMP LIGHT: BASE / MIDDLE / TOP chips and a Height field. Prefab: `"light": { ..., "anchor": "top", "height": 0.2 }`. **The visible source:** a light component is invisible, as in standard engines; it only lights things.

A visible bulb is an emissive body (LOOK Emissive, see the Textures component section): `2d_lamp` is a small emissive disc carrying a point light, and a bulb hanging above a post is a small raised emissive entity. (The light's own `glow` core was removed; an older file's `"glow"` key is ignored.) **Bloom**

(`system/bloom.h`, `bloom_raylib.c`, `resources/shaders/bloom.fs`): after the light map and before the editor overlays, `Bloom_Apply` copies the lit viewport from the screen into an image (`rlBlitFramebuffer`, which also resolves MSAA; same size, as a resolve cannot scale), keeps its near-white parts at a quarter of the size (bright pass: luminance above the effects'

`bloom_threshold`, 0.9 by default, easing in, so the parchment cell fill at about 0.87 does not glow), blurs them across and down, Bloom size times (a 9-tap Gaussian in 5 filtered taps; a blur of a blur is wider, so the blur width is about 1.73 x `BLUR_SPREAD`

(2) x sqrt(passes) x the downsample (4) screen pixels: about 20 px at the default 2, and the glow reaches 2 to 3 times that past a bright edge, in screen pixels whatever the zoom), and adds the result back over the viewport at the strength. It works on the image on screen, so whatever covers a bright thing hides its glow. EFFECTS tab Glow card:

Strength (0 to 1, 0 = off), Thresh and Size (blur passes, 1 to 6); the BLOOM preset is strength 0.6. The light map, bloom and the custom filter share `render_image_raylib.h`

(internal: make, draw and release their render textures, `RenderImage_CopyScreen` for the viewport copy, and `RenderImage_ShaderLoaded`: a shader that fails to compile comes back as raylib's default shader, which `IsShaderValid` still accepts). **Custom filter**

(`system/custom_filter.h`, `custom_filter_raylib.c`, `resources/shaders/custom.fs`): a fragment shader of your own run over the lit viewport, after the light map and before bloom (what it brightens still blooms). It is compiled on first use. **Recompiling shaders**

(`system/shaders.h`): the GRAPHICS tab's RECOMPILE SHADERS button, or F5, recompiles every shader from its file (`Shaders_RecompileAll`: post_process, lit_solid, bloom, custom).

Each module reloads its own (`PostFX_ReloadShader`, `Gfx2d_ReloadLitSolids`, which also rebuilds its vertex array as the attribute locations come from the shader, `Bloom_ReloadShader`, `CustomFilter_ReloadShader`): a version that compiles replaces the running one, one that does not is discarded (`RenderImage_DiscardShader`, which also frees the location table raylib leaves

behind) and the running one keeps going, with the GLSL error and its line number in the log. Debug builds read the shaders from the source tree (`RESOURCE_SOURCE_DIR`, set in CMakeLists.txt; `SHADER_PATH`), so an edit saved there shows on the next recompile without a rebuild; other builds read the copy beside the executable. The basis editor moved to Shift+F5.

The shader gets `texture0` (the lit world, `fragTexCoord` 0 .. 1 with y running up), `uTexSize`, `uTime` and `uParams` (P1 .. P4). EFFECTS tab Custom card: OFF / ON chips and P1 .. P4 fields (`custom`, `custom_p1` .. `custom_p4`; off, all 1 by default). The template passes the image through and has commented examples (grayscale, posterise, wobble, Sobel edge lines).

Limits: like the light map it is applied after the retro styles and screen effects; without the shader (web build) there is no bloom. A point light never acts as a sun: only a world's SunComponent does. **Walls are lit per pixel.**

`DrawExtrudedProfile` draws a solid's walls and outline edges through the lit-solid shader (`Gfx2d_BeginLitSolid` / `Gfx2d_DrawLitTriangle` / `Gfx2d_BeginLitOutline` / `Gfx2d_DrawLitLine` / `Gfx2d_EndLitSolid` in `gfx2d.h`;

`resources/shaders/lit_solid.vs` / `.fs`). raylib's batch has no spare vertex slot (its normal is normalised as it is set), so `gfx2d_raylib.c` keeps its own vertex buffer (rlgl's low-level VAO calls) whose vertices carry the window pixel, the projective w (the vertex shader scales the clip position by it, so the GPU interpolates perspective-correctly) and the world position

(x, y, height); pending batched drawing is flushed first, so draw order holds. Each vertex also carries its surface's outward normal: a wall's face normal (`ProfileFaceNormal`), or for an outline edge the average of the faces either side (`ProfileEdgeNormal`).

The fragment shader lights each pixel: the sun's shade (`ProfileFaceShade`'s rule, cel bands included) times the world's ambient light (`SceneLight.ambient_red/green/blue`, from the world's AMBIENCE or the nearest ancestor's; 1 with none), plus each point light in the world itself (`SceneLight.points`, up to `SCENE_MAX_POINT_LIGHTS` = 8, the shader's array size; listed by

`Lighting_ResolveForWorld` with `Lighting_IsLivePointLight`, the one test shared with the light map): amount = reach (1 at the light to 0 at its radius, by 3D distance to the light on the ground) x facing (the normal against the direction to the light); a wall facing a light brightens by 0.6 x amount x its colour, one facing away darkens by 0.3 x amount x its mean brightness.

Outline edges are rim-lit: the outline colour plus 0.8 x amount x the light's colour, facing judged by the edge's normal. The same rim light outlines flat entities and solids' roofs: every polygon outline goes through `DrawPolygonOutline`

(draw_primitives.h), which draws its edges as lit lines (each edge's normal at right angles to it, away from the centroid, at the polygon's height) when a point light of the world reaches it, and plain joined lines otherwise (no light, a corner behind the camera, or no shader). With cel shading each amount snaps to steps of 1 / bands.

A straight wall is two triangles; a textured taper is cut into a 4 x 4 grid to keep its bilinear texture layout. If the shader cannot load (or on the web build) walls are flat-shaded by the sun and the darkness only (`ProfileFaceShade`, `ProfileFaceNormal`).

Each drawn wall face is also recorded as a mask (`LightMap_AddMask`, cleared by `LightMap_ClearMasks` at the start of `UniverseRenderer_Draw`), and `LightMap_End` writes the masks into the map as "unchanged", so the ground's pool behind a wall never shows on it. Roofs, sprites and flat entities still take the light map.

**Shadows:** a point light with a solid (an entity drawn with an extrusion) in reach is drawn on its own (`LightMap_BeginShadowedLight` / `LightMap_EndShadowedLight`): its disc and then its shadows in black replace what is under them in a scratch image cleared to black, which is then added to the map, so a shadow removes only that light.

A point of a solid at height H lands h / (h - H) times as far from under a light at height h (`ShadowLanding`), so a solid lower than the light casts a shadow that ends: `Lighting_ForEachShadowRegion`

(world/lighting.h, shared with the 3D view) hands out the landed base (triangulated) and, per footprint edge, the band between where it lands from the base and from the top (a trapezoid). A solid as tall as the light or taller (or whose top lands beyond twice the radius) shadows out to an arc at twice the radius instead.

A solid whose base is above the light casts none, and nor does one round the light that rises above it (`ShadowCasterOf`, lighting.c). The 2D view fills each region black (`FillShadowRegion`). Cost: one clear and one full-region draw per shadowed light.

Limits: lights in another world (a parent's lamp) do not shade or shadow these walls; the wall term is not shadowed (a wall behind another solid is still lit by the lamp).

Point lights lift a dark world and also brighten and tint a fully lit one, up to 2x: the light map is stored at half scale (`LIGHT_MAP_SCALE`, `LightMap_Encode`; 128 = unchanged) and applied with a doubled multiply (`rlSetBlendFactors(RL_DST_COLOR, RL_SRC_COLOR, RL_FUNC_ADD)`, i.e. 2 x light x pixel), and the pass runs while any drawn world is dark or any point light is drawn.

**World components:** a world's id carries the WORLD tag, so a world can hold components; `EntityComponent_AppliesTo` (entity_components.h) says what applies to entities, worlds or both, and `EntityRegistry_AttachComponent` refuses the rest. AMBIENCE (`entities/ambience.h`: `darkness` 0 to 1 and the ambient `colour`) and SUN (`entities/sun.h`) apply to worlds only;

LIGHT (a point light) applies to entities and bodies only.

World records save their components under `"components"` with the same codec as entities (`SceneComponentCodec_Write` on the world's id; validated, then attached after the world exists; the root's previous components are removed first, as the root keeps its id across loads); an older file's root `"darkness"` loads as an AMBIENCE on the root.

When any drawn world is dark or a point light is drawn, after `PostFX_EndScene` and before the editor overlays `UniverseRenderer_DrawLighting` fills the light map (`system/light_map.h`, a viewport-sized render texture in `light_map_raylib.c`): cleared to the root world's ambient light (`AmbienceComponent_AmbientLight`: colour x (1 - darkness); fully lit with none), then each

nested world with its own AMBIENCE lays its ambient light over its grid area in draw order (replacing what is below, so a world without one shows its parent's), then `LightMap_BeginLights` switches to adding and each live point light of each drawn world is added as a soft disc projected through its world's matrix (flat on the ground, an ellipse under a tilted camera;

`Gfx2d_DrawTriangleColours` triangles from the light's colour x intensity at the centre to nothing at the rim), and the viewport is multiplied by twice it. Limits: no shadows; the light map is applied after the retro styles and screen effects, so it is neither pixelated nor curved. A point light draws a circle of its radius in its colour in the editor.

COMP view (State Manager): Colour, Radius, Intensity, Falloff and Height fields and BASE / MIDDLE / TOP chips. Prefab: `"light": { "type": "point", "colour": "#FFC870", "radius": 6, "intensity": 1 }` (`2d_lamp`; an optional `"falloff"` of 0 to 1, default 0.5). **Point-light shadows (3D view)** (`world/point_shadow.h`, `point_shadow.c`;

`UniverseRenderer3d_RenderPointShadows` in `world_renderer3d.c`; `Gfx3d_BeginPointShadows` / `BeginPointShadowFace` / `EndPointShadowFace` / `EndPointShadows` / `UsePointShadows` / `PointShadowSlot` in `gfx3d.h`): up to `POINT_SHADOW_MAX_LIGHTS`

(4) point lights per frame get a shadow map, the nearest to the camera focus, each keeping its slot unless a rival is closer than 0.8 times its distance (`POINT_SHADOW_KEEP_FACTOR`; ties go to the lower entity id), so two lights swapping rank do not flicker.

The maps share one 2D depth atlas (a slot is 3 x 2 faces of `POINT_SHADOW_FACE_SIZE` = 256 texels, with a 1-texel guard band so the 2 x 2 filter never leaves its face), drawn by `DrawUniverseShadows` after the sun's pass and before the post-process layer, with the sun's depth shader and the caster routines of the colour pass; a caster is culled against each face's frustum, and

the light's own carrier, sensors, billboards, sprite bodies, lines, hidden bodies and grounded flat entities cast nothing. `lit_solid.fs` multiplies a mapped light by `PointVisibility` (a bilinear compare with a constant bias, a slope term and a wall offset, `POINT_SHADOW_BIAS_TEXELS` / `SLOPE_FACTOR` / `SLOPE_CLAMP_TEXELS` / `NORMAL_TEXELS`) before the cel band snap;

`uPointShadowSlot[8]` (per light, 0 = no map) is keyed by the carrying entity id, so unmapped lights, the 2D view and a world without maps take the old path. A mapped light skips the old floor-only stencil shadow (no double shadow); lights beyond the budget keep it. A light shades and is shadowed only within its own world (cross-world shadows are not done).

The constants are all in `point_shadow.h`.

**Shared component cards.** `system/ui/component_cards.h` binds the LIGHT, SUN and AMBIENCE card fields for any panel, so the State Manager and the World Manager share one implementation. A panel registers a target getter with `ComponentCards_AddTarget`

(returns an owner index; the same getter returns the same owner) and calls `ComponentCards_BindLight` / `ComponentCards_BindSun` / `ComponentCards_BindAmbience` with its id prefix (`sm_light_`, `wm_sun_`, `wm_ambience_`); the binding key is owner x 16 + field. `ComponentCards_BuildDefault` builds the component an ADD attaches. **World Manager COMP tab**

(after PROPS): a LOOK card (the world's grid Fill and Line colours, `wm.look.fill` / `wm.look.line`; for the root world, which is not drawn as a grid, they are relabelled Background and Grid and replace the palette's viewport background and universe grid line in `UniverseRenderer_Draw`.

A root colour with alpha 0, the default, follows the UI palette and reads "auto"; typing `auto` resets it) and, for the primary shown world, Attached cards and Available ADD rows for SUN and AMBIENCE (`WorldManager_RefreshComponents` picks which each draw).

ADD and REMOVE go through the command queue (`EnqueueAttachComponent` / `EnqueueRemoveComponent`) like the Entity Manager's.

