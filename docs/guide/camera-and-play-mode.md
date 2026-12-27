# Camera and Play Mode

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

**The camera in 3D**

(`camera.h`, maths in `math/cvectors3d.h`): the tilted camera is an exact pinhole camera, so its orbit settings (focus plus `focus_height`, rotation, zoom, tilt, distance) also give a 4x4 view-projection (`Camera_ViewProjection`: source-space x, y and height z, Z up, to OpenGL-style clip space; a flat camera is orthographic top-down), point projection (`Camera_ProjectPoint3d`)

and screen rays (`Camera_ScreenRay`), all in our own code (no raylib camera). `Camera_VerifyProjection` runs at start-up and logs how closely they match the 2D ground mapping (`CAMERA 3D: ...`). This is the base of the 3D engine. **The 3D view** (`Camera2d.view_3d`, the CAMERA tab's 3D chip): `UniverseRenderer_Draw` hands the worlds to `UniverseRenderer3d_DrawWorlds`

(`world_renderer3d.c`), which builds each world's geometry in world-local coordinates (z up) and draws it through `gfx3d.h`

(`gfx3d_raylib.c`, shader `lit_solid3d.vs` with the 2D view's `lit_solid.fs`, whose new sun uniforms `uSunModel`, `uSunElevation`, `uSunShadow`, `uShadowMap`, `uShadowMatrix` and `uShadowParams` only `gfx3d_raylib.c` sets, so the 2D view runs the flat-sun code unchanged; and the depth-only `sun_depth.vs` / `sun_depth.fs` for the sun's map): depth-tested triangles, lit per pixel

by the world's sun, ambience and point lights. Each world is placed by its local-to-root matrix through `Camera_PixelProjection`; nested worlds' present cells are flat tiles (runs merged), extruded entities are solids from their rings, others flat faces (lifted 0.01 so the ground does not hide them), emissive bodies unlit.

The light map is skipped (the shader lights every surface). Outlines and nested worlds' grid lines (thin between present cells, a bold border) are window-pixel lines drawn by their own shader (`line3d.vs` / `.fs`, `Gfx3d_DrawLine`): widened in screen space, depth-tested and pulled a hair toward the camera, so solids hide what is behind them.

A solid's outline is its bottom and top rings plus a line up each real footprint corner (a turn above 25 degrees), so round solids get no stripes. Materials and tile textures paint the 3D surfaces with the 2D view's own rules: the wall texture coordinates are measured once per solid by `ExtrusionTexCoords_Measure` / `_Face`

(draw_primitives.h, shared with `DrawExtrudedProfile`), and the slot lookup, TOP coordinates and wall form are `WorldRenderer_LookSlotForSurface` / `_TopTextureCoords` / `_FaceFromSlot` (world_renderer.h).

Sprites replace the body as in 2D: flat on the ground, turned with the body, or upright as a billboard standing on its feet and turned to face along the view (the camera's screen-right in the world's local space).

Clear texels are discarded (`lit_solid.fs`), so a sprite's transparent corners do not hide what is behind them in the depth-tested 3D view (the 2D view writes no depth, so it looks the same).

The universe grid and axes are drawn first, culled to the camera's view box like the 2D grid, with depth writing off (`Gfx3d_SetDepthWrite`), so worlds' floors and solids paint over them as in 2D.

**The root world's floor** is drawn first, under everything: one quad over the visible universe in the background colour, lit by the root world's lights, with depth writing off like the grid drawn on it. **Ground shadows in 3D**

(`DrawLitGround3d`) use the same regions as the 2D view as multi-pass lighting: a world's floor is drawn lit without the point lights some solid of the world blocks (`Lighting_LightCastsShadows`); then per blocked light its shadow regions are marked in the target's alpha (`Gfx3d_SetBlend(GFX3D_BLEND_MARK_SHADOW)`, drawn a hair nearer, `uDepthPull` in `lit_solid3d.vs`), the

floor is drawn again lit by that light alone and added outside the marks (`ADD_UNSHADOWED`: source x target alpha + target), and the marks are cleared (`CLEAR_SHADOW`). So a shadow takes away exactly that light's share of the floor however many shadows overlap, and the ambience and other lights stay.

Airborne bodies drop their translucent footprint straight down, as in 2D (`DrawDropShadows3d`). Limits: shadows fall on the floor only (not on walls, flat bodies or other solids); a target without an alpha channel shows no shadows; the sun casts none (it has no elevation). Shadow maps (shadows on everything) are planned for later.

**Render styles in 3D**: each world's render style (World Manager, FLAGS) applies in the 3D view as in the 2D view, through the same layers (`PostFX_SelectWorldStyle` with `Universe_ResolveWorldStyle`; `SelectWorldStyle3d` ends the 3D pass into the closing layer and begins it again in the new one).

A layer's depth is not kept when it is pasted onto the screen, so the worlds are drawn far to near (`SortWorldsFarToNear`: by the view depth of each family's root-level world, each family parents first): where two differently styled worlds overlap on screen the nearer covers the farther, which is right unless their solids interleave.

The root world's floor, grid and entities use the global style; the 2D view's body pass switches styles the same way.

**Play mode** (`system/player_system.h`, `player_system.c`). The toolbar's play button (`CMD_TOGGLE_PLAY`, "toggle-play") or Ctrl+P possesses the selected 3D body if it can move (not static or pinned); Esc or Ctrl+P leaves. Entering does not run the world. While playing, `UpdateInputSystem` skips the whole route chain (as the modal dialog gate does):

`PlayerSystem_UpdateInput`, then `WorldSystem_TickSimulation`, then `PlayerSystem_PlaceCamera`. The cursor is captured (`DisableCursor`; Esc is no longer raylib's exit key). The editor's handles, markers and selection outlines are not drawn. Mouse look turns the heading and tilts the view from nearly straight down to 80 degrees above level.

W, A, S, D ease the body's level velocity toward 4 units per second along the heading (gravity left as it is); the body is kept upright facing the heading (its +y) with no spin. The wheel moves the camera from first person (distance 0, at 80% of the body's top above its centre) to third person, up to 12 units back along the view.

A ray back from the head shortens it: against bodies (`World3d_RayCast`, started outside the body), the world's border walls and blocks (`World3d_RayCastStatic`: the border planes, then a cell-by-cell grid traversal of the blocks, met where the ray is within a block's height or comes down through its top), and the floor. It is pulled in at once and let out gently.

Below 1.5 times the body's reach the body is not drawn. P runs or pauses the played body's world (`TogglePause`). The look speed is the GRAPHICS tab's Look speed field (`gfx.look_speed`, `GraphicsSettings.look_speed`, 0.1 to 5, saved as `look_speed` in settings.json). The editor's camera state is saved on entry and restored on exit. Nothing is saved in the scene.

**The eye camera** (`camera.h`). `Camera_PlaceEye` places the orbit camera as an eye: rotation and tilt (up to `CAMERA_EYE_MAX_TILT`, about 170 degrees, past the orbit controls' `CAMERA_MAX_TILT`), a field of view (the pinhole distance is the view's half width over tan(fov / 2)), and the focus a short way ahead of the eye with its own `focus_height`

(the zoom set so that distance is right). The ground mapping in `UpdateCameraFull` includes the focus height (its third column gains `H zoom sin(tilt)` and `1 + H zoom cos(tilt) / d`), so the 2D ground mapping, picking and culling always match the 3D view. `far_ratio`

(0 = `CAMERA_FAR_DEPTH_RATIO`) sets how many camera distances the 3D view and the visible ground box (`GetCameraView`) reach; the player camera uses 400, with its focus 1 unit ahead, so its near plane is 0.1 units and its far 400. `Camera_Heading` and `Camera_LookDirection` give the view's direction.

`UniverseSystem_Get/SetCameraState` carry the focus height, far ratio and 3D flag too.

