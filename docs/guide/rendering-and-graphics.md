# Rendering, Post-Process and Graphics Settings

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

### Per-world render style

**Dither grid** (`dither_grid`, the Dither card's RETRO PX / SCREEN PX chips). RETRO (the default, and every older style) counts the dither pattern's cells in retro pixels, so the pattern is as coarse as the pixelation.

SCREEN counts them in window pixels (`gl_FragCoord` in `post_process.fs`, uniform `uDitherGrid`): a big retro pixel keeps one colour while the threshold changes from window pixel to window pixel inside it, the fine cross-hatch the PS1 left by dithering 24-bit colour down to 15 bits at its output resolution. For that look:

Levels 32, Dither about 1, BAYER with Matrix 4, Cell size 1, SCREEN PX. **Changes /s** animates the dither: a BAYER grid stays put and its thresholds are turned round by whole grid steps (golden-ratio sequence), so the dots blink in place with each colour's share of raised pixels unchanged (moving the grid read as the pattern shuffling about);

NOISE and the drawn patterns jump to a random place each change. Levels and the Red / Green / Blue overrides are whole numbers.

**Order of the look, and the 2D light map.** In `post_process.fs` the colour reduction (levels and dither, or the palette) now comes LAST of the look's colour changes, after edge lines and grain, so every pixel of the look lands on a level; only the screen effects (pattern, mask, vignette) sit on top.

In the 2D view a lit frame (`UniverseRenderer_LightingActive`: a drawn world dark or a point light drawn) is drawn as a LIT scene:

`PostFX_BeginScene(..., lit)` keeps every layer in its own reserved target (`PostFXBackend_BeginTarget(..., reserve)`, 8 slots), `PostFX_EndDrawing` closes the last, `DrawUniverseLighting` builds the light map exactly as before, and `PostFX_EndScene` presents the held layers with the map (`LightMap_TakeImage`) multiplied in first in the shader (`uLightMap`, `uLightPlace`,

sampled at each retro pixel's centre so a retro pixel keeps one colour), before grading, levels and dither. That replaces the old separate full-viewport multiply pass (`LightMap_Apply`, still used when the shader is not running). The 3D view lights its surfaces per pixel while drawing, so it was already in the right order.

**Lines in pixelated layers: one width rule** (`LineRasterWidth` in `math/line_raster.h`, set up by `OpenLayer` in `post_process.c` through `Gfx2d_SetLineSampling`, read by `Gfx2d_LineWidthFor` and `Gfx3d_DrawLine`; `line3d.vs` only draws the width it is given).

A low-res layer is point sampled, one value per retro pixel (the `blockSize` of `post_process.fs`: two texels with SOFT sampling, wider or taller by the pixel aspect, each texel the layer's scale in window pixels), so a line shows wherever a sample point falls inside its band and its thickness is the number of sample points the band holds, which depends on the band's extent

along the lattice axis it is most aligned with.

A band exactly n spacings long along that axis holds exactly n samples at any position and slope, so every line (2D lines, outlines, rectangle outlines, the lit solids' edges, the 3D view's lines) is drawn at `w = n * spacing * |u|`, n being its requested width in whole retro pixels (at least one), `spacing` the lattice's spacing across its dominant axis and `|u|` the cosine of

its angle to that axis; a rectangle outline's horizontal and vertical edges take their own spacing. `LINE_RASTER_MARGIN` (1.01) keeps the GPU's rounding of band edges from dropping a sample, so a line never has fewer than n samples and a few in a hundred get one more.

This replaced a floor of one retro pixel times 1.15, under which lines broke up or vanished at some sizes and about one line in seven came out twice as thick; the rule has no tuning constant beyond the margin, and `tests/line_raster_test.c` proves the property by brute force (6.3 million band positions over square and wide or tall lattices, none with fewer than n samples, none

with more than n + 1). A diagonal line is thinner across itself than a horizontal one of the same n, which is inherent to a pixel grid.

In the 3D view a line's depth pull toward the camera (`DEPTH_PULL`) grows with its width in window pixels, because its corners take their end's depth while the floor under a corner of a wide line is deeper at a low angle; one-pixel lines keep the base pull.

Checked by screenshots of the same view at pixel sizes 2 to 8: with the old floor whole lines across the floor were missing at sizes 3 to 8 (none after it), and with the width rule every horizontal floor line measures exactly one retro pixel at sizes 2, 3, 4, 6 and 8 (12 of 12 each).

The world layer is drawn through a low-res pass (`system/post_process.h`): a small render target at `pixel_size` window pixels per retro pixel, enlarged with point filtering and quantised / dithered by `resources/shaders/post_process.fs`. The global style (picked in the Visual panel's STYLES tab) is the default. **Look editor**

(`look_editor.c/.h`): the Visual panel (`visual_panel.xml`, the lower host of the left column) has, after CAMERA and GRAPHICS, the tabs **STYLES** (a `< NAME >` dropdown row for the style and one for the effects preset, each with a Name field and SAVE AS), **LOOK** (the live style's values, one card per shader stage in one scrolling column) and **EFFECTS**.

The Visual panel loads the markup and hands the look editor its bindings (`LookEditor_ResolveBinding`), its view host (`LookEditor_Register`) and a per-frame refresh (`LookEditor_Refresh`). Each side column is split evenly between its two hosts (`visual_panel_height_factor` / `utility_panel_height_factor` 0.5), and nothing is docked under the game viewport.

Each card reads kind, then amount, then shape (the dither pattern before its amount; see UI_STYLE_GUIDE.md "Card order"), and dropdown buttons carry the dropdown mark (`Dropdown_MarkButton`; the COMP cards' fold marks are the same family, `UIIcon_DrawFold*`). A number or colour field whose setting has no effect with the live values is **dimmed**

(`TextBoxData.dimmed`, drawn in the read-only look but still editable) from its table row's `active` function, the same rule that lights choice chips: the dither scale while there is no dither, the levels while a palette replaces them. What the tabs show is always what is applied:

OFF is the neutral values (`POSTFX_PARAMS_NEUTRAL`; there is no separate on / off switch, the pass simply skips a neutral look, `ParamsActive`), so an edit made from OFF starts from neutral. **Dropdowns**

(`system/ui/dropdown.h`, `dropdown.xml`): one shared list that opens under its button (above it when there is no room below) on its own view host over the button's panel viewport, drawn over every panel and hit-tested first (`Dropdown_GetRoot` heads the input roots); its width is the button's and its height hugs the items up to the panel (a longer list scrolls).

Hovering an item reports it (`on_hover`), clicking picks it (`on_pick`), and Esc or a press anywhere else closes it (`on_cancel`). The look editor uses it for the style and preset pickers, the palette and any choice row whose markup has a single button `style_<key>` / `fx_<key>` instead of chip slots (today the dither pattern).

Every list previews live: on opening, the look is kept (`Look_TakeSnapshot`: values and base entries); each hover puts it back and applies the hovered item, a pick keeps it, a cancel puts it back. `<` and `>` beside a picker or the palette step through the entries. Chips stay for short choices (2 to 4).

The picker button shows the **base** entry (`PostFX_GetBaseStyle` / `PostFX_GetBaseEffects`: the one the live values were last set from), marked `*` while they are edited (`PostFX_StyleEdited` / `PostFX_EffectsEdited`); picking it again applies it afresh, dropping the edits.

A choice chip is lit only while its choice is in effect (`PostFxField.active`, for example the dither type only while the dither has strength). Every number of the SETTINGS and EFFECTS tabs is a **slider field**

(`UISlider` in ui.h, set up from the table by `UIElement_ConfigureSlider`; a mode of the ordinary textbox, so its label, binding and unit stay): a band across the box from the neutral value to the current one (amber while "on", dimmed for values that only shape an effect); dragging scrubs the value relative to where the press began (the box width is the whole range, Shift for a

tenth); a plain click toggles it between neutral and the last other value (or the row's `on_value` the first time); double-click (or Ctrl+click) types a value; the double-click undoes its first click's toggle. Ctrl+wheel over any slider nudges it: 1 on a whole-number row, a hundredth of the range otherwise, a tenth with Shift. Rows whose `on_value` is `POSTFX_DRAG_ONLY`

(spacing, size, scale, angles, thresholds, P1 .. P4) do not toggle: a click types instead. Picking a choice that is not in effect switches its controlling number on (`PostFxField.switch_key`: BAYER 4 sets the dither strength), and picking a style or preset forgets the sliders' remembered values.

Input lives in ui_input.c (`Slider_*`), drawing in ui_renderer.c (`DrawSliderBarClipped`). **SAVE AS STYLE**

(`StyleCatalogue_Save`) writes the live values to styles.json under the typed name (lower-cased, spaces as `_`; a style of that name is replaced in place and keeps its label, otherwise it is added at the end), writing only the settings that differ from neutral (numbers rounded to 4 decimals) and its palette by the name of a file palette with the same colours, or a new palette

under the style's name. The file is rewritten one palette or style per line, the catalogue reloads (the other styles keep their indices) and the saved style is chosen. Debug builds read and write the source tree's styles.json (`RESOURCE_SOURCE_DIR`, as for the shaders), so the build's resource copy does not overwrite a saved style.

The **EFFECTS** tab shows the live effects through the effects table (`fx.<key>` bindings, chip slots `fx_<key>_<n>`). The STYLES tab has a second picker under the styles for **effects presets** (dropdown, Name, SAVE AS EFFECTS). look_editor.c has one implementation for both value sets (`Values_*`) and both pickers (`Picker_*`).

**Look settings:** a style (`PostFxParams`) has, in shader order:

Pixels (`pixel`, `pixel_aspect` 0.25 to 4, `sampling` sharp / soft, `chroma` aberration), Tone (`exposure` stops, `brightness`, `contrast`, `gamma`, `toe`, `shoulder`), Colour (`saturation`, `vibrance`, `hue` degrees, `temperature`, `tint`), Split tone (`shadow_colour`, `highlight_colour`, `split`, `split_balance`), Haze (`haze`, `haze_colour`, by height on screen), Colours

(`levels`, `levels_r/g/b`, and `quantise` colour / brightness, shown as Match by, which also says how colours are matched to a palette), Dither (`dither` strength, `dither_type` bayer / noise / halftone / lines / crosshatch, `dither_matrix` the Bayer grid 2, 4 or 8 (a power of two, `PostFxField.power_of_two`, snapped by the clamp; the old `bayer2` / `bayer4` / `bayer8` names

still load), `dither_scale`, `dither_rate` changes per second, `dither_angle`), Edge lines (`edge`, `edge_threshold`, `edge_colour`) and Grain (`grain`, `grain_size`, `grain_colour` mono / colour, `grain_rate` new patterns per second: 60 every frame, lower for a stop-motion flicker, 0 one fixed pattern on the screen).

Every setting is one row of the settings table (`PostFX_Fields` in post_process.c: styles.json key, kind number / choice / colour, offset, range):

`PostFX_ClampParams`, the catalogue's loader (`ReadSettings`), the catalogue's saver, the LOOK tab (`style.<key>` bindings, chip slots `style_<key>_<n>`) and `PostFX_ParamsEqual` all read it, so a new setting is a table row, a struct member, its shader step and its LOOK field.

Every key is optional in styles.json and defaults to neutral (`POSTFX_PARAMS`), so older styles look as before. SOFT sampling draws a retro layer at twice the density and the shader averages each 2 x 2 block (`layer_block`); pixel aspect is done in the shader by snapping where it samples. The shader's new values are packed four to a vec4 (`SetLookUniforms`).

The styles come from the style catalogue (`system/style_catalogue.h`, loaded on first use from `resources/styles.json`; OFF is built in at index 0, the file's styles follow in list order, and a missing or invalid file falls back to built-in 16-BIT and 8-BIT). A style is a catalogue index in memory and its name in files.

A style may name a palette from the file's `palettes` map (2 to 16 colours, any `Colour_ParseText` form) with `quantise` `colour` (each pixel becomes the closest palette colour, after a Bayer offset scaled to the palette spacing; replaces Levels) or `brightness`

(brightness runs smoothly along the palette in list order: sepia, duotone); the shader receives `uPalette[16]`, `uPaletteSize` and `uPaletteMode`.

The catalogue keeps the parsed palettes (`StyleCatalogue_PaletteCount` / `StyleCatalogue_GetPalette`, label = name in upper case), and the LOOK tab's Colours card has a `< NAME >` row (`Palette_*` in look_editor.c): the name opens a dropdown of NONE and the palettes in file order, and `<`

`>` step through them; the name is found from the live colours (CUSTOM when they match no palette) and is lit while a palette is in effect. The old `palette_mode` key (`ramp`) is still read as `quantise` `brightness`. The **effects**

(`PostFxEffects`) are one set over the whole world view, independent of the style, built from low-level settings described by a second settings table (`PostFX_EffectsFields`; the table code, `PostFX_ClampFields`, `PostFX_FindField`, the catalogue's `ReadFields` / `AddFields`, serves both):

Pattern (`pattern` none / lines / grid / dots, `pattern_spacing`, `pattern_thickness` px, `pattern_angle`, `pattern_dark`), Mask (`mask` columns / slots, `mask_width` px, `mask_strength`), Vignette (`vignette` strength, `vignette_radius`, `vignette_falloff` power, `vignette_roundness`), Warp (`curve`, `corner`), Glow (`bloom` strength, `bloom_threshold`, `bloom_size` passes),

Cel (`cel_bands`, below 2 off) and Custom (`custom` off / on, `custom_p1` .. `custom_p4`). A strength of 0 turns its effect off (`POSTFX_EFFECTS_NEUTRAL` is every effect off). Effects presets are the `effects` array of styles.json (`EffectsCatalogue_*` in `style_catalogue.h`, OFF built in at index 0; shipped:

CRT, SCANLINES, VIGNETTE, BLOOM, CEL, the old effects at their old values). A style may name one (`"effects": "crt"`): choosing that style also applies it, while a style that names none leaves the chosen preset. `settings.json` stores the chosen preset by name (`effects`); edited effects are not saved until SAVE AS EFFECTS.

The screen steps (pattern, mask, vignette and warp; the shader receives them as `uPattern`, `uScreen`, `uVignette` and `uWarp`) run on every layer in window pixels:

CRT scanlines are LINES at spacing 3, thickness 1, dark 0.22, and an aperture grille is COLUMNS at width 1, tint 0.05; while any is on (`PostFX_EffectsUseScreen`), an OFF layer is drawn through the shader at full resolution, and outside the screen the colour goes black but keeps its alpha, so a world in its own layer does not paint over the others.

Cel is not a shader step: the renderer copies `PostFX_ActiveCelBands()` into `SceneLight.shade_bands` for each world, and `ProfileFaceShade` snaps each wall face's shade to that many tones between ambient and full brightness. Shipped styles: 16-BIT, 8-BIT, GAMEBOY, PICO-8, CGA, SEPIA, 1-BIT, AMBER, PHOSPHOR, BLUEPRINT, VIRTUAL BOY, THERMAL, C64 and DUOTONE.

The World Manager FLAGS tab (`wm_style_0` .. `wm_style_25`, INHERIT first) holds one chip slot per possible style; C fills the labels and hides the unused slots, and each chip is highlighted by a query binding (`PanelShared_SetupBoundChip`). A world can carry its own:

`World2d.style_id` is 0 to inherit (the parent world's style, else the global one) or 1 + a catalogue index (1 OFF, 2 the first file style, ...); `Universe_ResolveWorldStyle` returns the effective id. Set it in the World Manager, FLAGS tab, Render Style chips (applies to every selected world; the root world has no style).

**Draw order.** `DrawUniverseWorlds` draws in two passes: every visible nested world's ground (`DrawWorldGround`: grid and cells), then the root world's entities and each nested world's entities (`DrawWorldEntities`), so a flat world never covers a solid standing in front of it. Entities of different worlds are not depth-sorted against each other. A styled world is selected once per pass.

**Layers.** `PostFX_BeginScene` opens a layer at the global style.

The universe renderer (`DrawUniverseWorlds` in `universe_renderer.c`) calls `PostFX_SelectWorldStyle` before each world's ground and entities: when the effective style differs from the open layer's, that layer is presented to the screen and a new one starts at the new style's pixel size, and after the last world the global style is selected again so the camera marker and debug

overlays use it. The editor overlays (selection highlights, drop ghost, marquee) draw after `PostFX_EndScene` (`DrawUniverseOverlays`), so they stay sharp in any style. The whole world layer, overlays included, is clipped to the game viewport (`Gfx2d_BeginClip`); inside a low-res layer `gfx2d` widens every line to at least one retro pixel (`Gfx2d_SetMinLineWidth`).

Worlds draw in depth-first order, so each layer covers the ones before it, in order. A layer that is OFF draws straight to the screen. The backend keeps up to four render targets, one per size, so switching layers allocates nothing per frame. Cost: one clear and one full-region present per layer.

Limits: a styled world's layer covers earlier layers inside the whole viewport rectangle (transparent where nothing is drawn, so only drawn pixels show), and the pixel grids of different layers are not aligned to each other.

Scene file: a world with its own style writes `"style": "16bit"` (inherit is left out); an unknown name warns and inherits.

### Graphics settings

`system/graphics_settings.h` holds the player's graphics options in one `GraphicsSettings` struct, saved to `settings.json` in the user data folder (`user/`, shared by every build; `filesystem/user_data.h`) (a flat JSON object: `msaa`, `vsync`, `fps_cap`, `render_style` ("off" / "16bit" / "8bit", the per-world style names), `render_scale` (0.25 to 2, 1 = native) and `min_line_width` (1 to 4 px); a missing file or key keeps the default:

MSAA on, VSync off, 60 FPS, OFF, 1, 1). `main` calls `GraphicsSettings_Load` and `GraphicsSettings_ApplyWindowFlags` before `InitWindow` and `GraphicsSettings_ApplyLive` after it. MSAA (4x, `FLAG_MSAA_4X_HINT`) is fixed when the window is created, so changing it is **restart-only** (`GraphicsSettings_RestartPending` reports a pending change);

VSync, the FPS cap (0 = unlimited), the render style, the render scale and Min line apply at once (`GraphicsSettings_ApplyLive` runs after `PostFX_Init`).

The render style is saved by `GraphicsSettings_SetRenderStyle`, which the STYLE chips and the ` hotkey (`PostFX_NextStyle`) call; edited Pixel / Levels / Dither values are not saved. **Render scale** supersamples layers that have no retro style: `OpenLayer` in `post_process.c` draws such a layer into a target `render_scale` times the region (window pixels per texel below 1, no

line floor, since the transform widens lines by the same factor) and `PostFXBackend_Present` shrinks it back with bilinear filtering and no shader. Retro layers are unchanged. Only 2X is offered: the target is not multisampled, so it replaces MSAA for those worlds (about the same edge quality, plus smoothed texture edges), and at 1.5x lines resample unevenly and look patchy (a

1 px line is 1 or 2 texels depending on its position, sampled at a varying offset). **Min line** is the floor `EntityLineWidthOnScreen` applies to zoomed-out outlines. Each setter saves the file when its value changes. MSAA smooths what is drawn straight to the window (an OFF-style world, the UI); a 16-bit / 8-bit layer is drawn into a render target, which is not multisampled.

**Window mode** (`window`: "1800x900", the default, "1920x1080" or "fullscreen"; restart-only):

`GraphicsSettings_ApplyWindowFlags` adds `FLAG_WINDOW_UNDECORATED` for fullscreen and `GraphicsSettings_WindowCreateSize` gives the InitWindow size (0 x 0 for fullscreen, which raylib reads as the monitor's size, so it is a borderless window covering the monitor with no video mode change). `main` reads the real size back into `screenWidth` / `screenHeight`

(no longer constants) before the viewport layout is built, and the layout and auto UI scale follow from that size.

The options are edited in the Visual panel's **GRAPHICS** tab (`visual_panel.xml`, wired in `visual_panel_system.c`):

Window chips (1800X900 / 1920X1080 / FULL, `gfx.window.*`, marked `*`), MSAA and VSYNC chips (ACTIVE when on), an FPS cap field (`gfx.fps_cap`, `fps` unit, 0 = unlimited), a Resolution field (`gfx.render_scale`, x unit, 0.25 to 2, applied on ENTER; below 1 renders fewer, blockier pixels), a Min line field (`gfx.min_line`, px) and a note.

A restart-only option is marked `*` after its name, and the note "* applies after restart" takes the DANGER role while such a change is pending (`GraphicsSettings_RestartPending`); it returns to its own colours if the change is undone.

