# Repository Guide

This document is a working guide to the `raylib-testing` repository. It records the project structure, build workflow, runtime architecture, and UI layout rules that are otherwise spread across source files and configuration.

## Project Overview

This is a C11 raylib application with a 2D physics/world simulation, multiple UI panels, coordinate-space helpers, and an editor-oriented gameplay screen. The project is still based on the raylib game-template structure, so the top-level README contains template placeholders and is not the best source for current application behaviour.

The main dependency is raylib 5.5. CMake downloads it through `FetchContent` unless a local raylib source directory is supplied.

## Repository Layout

- `include/` contains public headers grouped by subsystem.
- `src/` contains the application entry point, screen implementations, and grouped C implementations.
- `src/common/` contains shared low-level utilities such as collections, memory, math, colour, and input helpers.
- `src/engine/` contains the runtime engine modules, including physics, world, camera, editor, and UI systems.
- `src/resources/` contains runtime resources copied beside the built executable.
- `projects/VS2022/` contains the Visual Studio solution and project files from the template.
- `docs/` contains technical and architectural notes.
- `build/` contains generated CMake files, object files, executables, and downloaded dependencies. It is generated output, not source.
- `.vscode/tasks.json` defines the supported CMake tasks.
- `.vscode/launch.json` defines the Visual Studio debugger and the PATH-based debugger configurations.

Important source areas include:

| Area | Responsibility |
| --- | --- |
| `src/raylib_game.c` | Application globals, screen lifecycle, transitions, and the main loop. |
| `src/engine/system/` | Cross-cutting systems such as panels, input routing, viewport management, debugging, and utility functions. |
| `src/engine/ui/` | UI element trees, layout, constructors, text fields, rendering, and input handling. |
| `src/engine/world/` | Universe and world state, world rendering, and entity lookup. |
| `src/engine/physics/` | Newtonoid/entity physics and related simulation data. |
| `src/common/math/` | Vectors, geometry, coordinate spaces, and transforms. |
| `src/common/memory/` and `src/common/collections/` | Allocation wrappers, pools, arrays, and maps. |
| `src/engine/camera/` and `src/common/input/` | Camera transforms and shared pointer/drag input state. |

CMake recursively includes `.c` files under `src/`, excluding generated `CMakeFiles` directories and `DEPRECATED` directories. A new source file under `src/` is therefore normally picked up automatically after CMake reconfiguration.

## Build and Debug

The preferred Windows workflow is the VS Code task `Build (PATH)`. It configures Debug output in `build/Debug` and then builds it:

```text
cmake -DCMAKE_BUILD_TYPE=Debug -S . -B build/Debug
cmake --build build/Debug
```

The resulting executable is normally:

```text
build/Debug/raylib-game/raylib-game.exe
```

The `Build` task uses the Visual Studio 2026 generator and writes to `build`, with the executable under `build/raylib-game/Debug/`.

The matching VS Code launch configurations are `Build and Debug (PATH)` and `Build and Debug`. Stop a running debugger before rebuilding if the executable is locked by the active process.

CMake copies `src/resources/` into the executable directory after a native build. The debugger working directory is set to that directory so relative resource paths resolve correctly.

There is currently no dedicated test file or test target in the repository. Use the configured CMake build as the compile/link check and exercise runtime behaviour through the debugger.

## Runtime Structure

`src/raylib_game.c` owns the application-level screen handler table. The application moves through the logo, title, and gameplay screens using paired direct and transition initialisers, update/draw callbacks, and finish codes.

Gameplay initialisation sets up the viewport, world/universe systems, UI systems, and editor state. Each frame generally routes input through the UI and world systems, updates simulation state, and draws the active world and UI layers.

The UI is a tree of `UIElement` nodes. Each node stores:

- authored and resolved offsets;
- child spacing and padding;
- a size mode and dimensions;
- local and screen layout boxes;
- optional type-specific data;
- parent, first-child, and next-sibling links;
- enabled, focus, dirty, draggable, and interaction state.

`UI_LayoutSubtree()` performs layout in this order:

1. Measure enabled descendants and padding.
2. Resolve the current element against its parent box.
3. Distribute immediate children according to child spacing.
4. Recursively lay out each child.

Use the shared constructors in `src/engine/ui/ui_constructors.c` and `CreateUIContainer()` when creating panel controls. They centralise palette colours, spacing, enabled state, dragging, and common text-field/button setup.

## UI Size Modes

> For authoring UI from XML markup (tags, attributes, bindings), see
> [`UI_MARKUP_SYNTAX.md`](UI_MARKUP_SYNTAX.md). This section covers the underlying
> sizing model that markup's `width`/`height`/`size` attributes map onto.

UI layout values (sizes, offsets, padding, gaps, border weights) are authored in **UI pixels**.
Each panel's coordinate space is built in `ViewHostSystem_InitRoot` so one layout unit is one UI
pixel, drawn at the integer UI pixel scale (`GetViewportUIPixelScale()`, chosen from the window
height; F9/F10 step it). Bitmap fonts and border weights are multiplied by the same scale at draw
time, so text and lines stay crisp. The docked panel regions themselves are still sized in game
units by `viewport_system.c`.

Sizing is **per-axis**. `Size` holds one authored `dimensions` pair plus an independent
`AxisSizeMode` for each axis — `width_mode` and `height_mode`. Every element always has a
mode on both axes; the only question is whether it is authored in markup or supplied by a
default (see "Where sizes come from" below).

```c
typedef enum { AXIS_FIXED, AXIS_PERCENT, AXIS_FILL, AXIS_HUG } AxisSizeMode;

typedef struct {
    Vector2d dimensions;   // Per-axis authored value; its meaning depends on that axis's mode.
    AxisSizeMode width_mode;
    AxisSizeMode height_mode;
} Size;
```

| Axis mode | Meaning on that axis | Reads `dimensions`? |
| --- | --- | --- |
| `AXIS_FIXED` | The authored literal (UI pixels). | Yes — it is the value. |
| `AXIS_PERCENT` | A 0..1 fraction of the parent content extent. | Yes — as the fraction. |
| `AXIS_FILL` | Take all remaining parent content extent on that axis. | No. |
| `AXIS_HUG` | Shrink to fit children + padding. If the authored dimension on that axis is `> 0` it is a **max cap** (hug but never exceed it); `0`/absent means uncapped. | Optionally — as a cap. |

Because the two axes are independent, a single element can mix modes. The common
combinations have convenience macros in `include/ui/ui.h`:

```c
#define UI_SIZE_FIXED(w, h)      ((Size){{(w),(h)}, AXIS_FIXED,   AXIS_FIXED})
#define UI_SIZE_PERCENT(w, h)    ((Size){{(w),(h)}, AXIS_PERCENT, AXIS_PERCENT})
#define UI_SIZE_FILL             ((Size){{0,0},     AXIS_FILL,    AXIS_FILL})
#define UI_SIZE_HUG              ((Size){{0,0},     AXIS_HUG,     AXIS_HUG})    // fit children, both axes
#define UI_SIZE_HUG_CAPPED(w, h) ((Size){{(w),(h)}, AXIS_HUG,     AXIS_HUG})    // fit children, capped per axis
#define UI_SIZE_HUG_WIDTH        ((Size){{0,0},     AXIS_HUG,     AXIS_FILL})   // width hugs, height fills
#define UI_SIZE_HUG_HEIGHT       ((Size){{0,0},     AXIS_FILL,    AXIS_HUG})    // width fills, height hugs
```

The "hug" macros name the **hugged (content-driven) axis**; the other axis fills the parent.
`AXIS_HUG` with a cap replaces the former dedicated "content max" mode — a capped hug is
just `AXIS_HUG` plus a `dimensions` value.

The layout helpers in `src/engine/ui/ui.c` resolve each axis independently: `width_mode`
drives horizontal decisions and `height_mode` drives vertical decisions, through the two
pure resolvers `ResolveAxisExtent` and `ResolveMeasurementAxisAvailable`. For a `HUG` axis,
changing a `0` placeholder dimension to another `0` must not change layout; a non-zero value
turns it into a cap.

Content measurement follows the UI tree: it measures enabled children and the element's
padding. A leaf label or textbox does not become text-metric-sized merely by hugging; give
leaf controls an explicit size or place them inside a measured container.

### Authoring size in XML

Markup sets the mode with two attributes and supplies numbers with `size`:

```xml
<Container width="hug"  height="fill" layout="stack_wrap" />  <!-- width hugs content, height fills -->
<Container width="fill" height="hug" />                             <!-- width fills, height hugs content -->
<Button  size="161,25" width="fixed" height="fixed" />          <!-- explicit fixed box -->
<Button  size="161,25" />                                       <!-- same: size= with no mode infers fixed -->
```

- `width` / `height` take `fixed` | `percent` | `fill` | `hug`.
- `size="w,h"` supplies the numbers; their meaning depends on each axis's mode (literal for
  fixed, fraction for percent, **max cap for hug**, ignored for fill). A single `size="v"`
  applies to both axes.
- `offset="x,y"` + `offset-mode="fixed"|"percent"` position the element (legacy `x=`/`y=`/
  `offset-type=` are still accepted).

**Per-axis mode inference** (applied to width and height independently, in
`UILoader_ExtractCommonAttrs`): an explicit `width`/`height` wins; otherwise if `size`
provides a value for that axis the mode defaults to `fixed`; otherwise the axis takes the
builder's natural default. The loader emits a `LOADER_WARNING` when a `size` value is
supplied to a `fill` axis (the value is dead) or a `percent` value falls outside `0..1`.

### Where sizes come from

Each element's effective size resolves through three layers, highest priority first:

1. **Explicit** markup — `width`/`height` (and `size` for the numbers).
2. **Inferred** — `size` with no mode implies `fixed` per axis.
3. **Builder default** — neither given, so the builder supplies a `Size`. Buttons default to
   `ui_standard_button_size`, text fields to `ui_standard_control_size`, containers
   to `ui_standard_container_size`, and `<View>`/`<ViewHost>` to `ui_fill_container_size`
   (fill/fill). Buttons and text-field rows are **fill width x fixed 0.5 height**, so they
   span their container's inner width. The `Size`/`Layout`/padding default constants live in
   `src/engine/system/ui_system.c`; every UI pixel constant (`UI_*_PX`) and the named `size=` keyword
   values live in `include/ui/ui_metrics.h`.

**Text-field label column.** A `UI_ELEMENT_TEXTFIELD` row (built by
`CreateLabeledFieldElement`) holds a fixed-width label column and a fill-width input placed
at a fixed x offset equal to the column. `AlignTextFieldLabelColumns` in `ui.c` runs at the
start of each element's measure: it sizes one column for all text-field rows that share a
parent, from the longest label's bitmap-font run + 2 px (capped at 60 % of the parent's
content width), so labels such as "Restitution" are never truncated. Text runs are measured in
UI pixels directly, so the column is exact from the first layout; `ui_standard_textfield_label_width`
(118 px) is only the constructor's initial value. The stacked field layout is the default
(`TextBoxData.stacked_field`): those rows are skipped by the pass and keep exactly that 118 px column,
so the pass now only serves rows that opt out with `field-layout="inline"` (the State Manager Relation row). A stacked `vector2` row is two control rows + the 3 px stack gap tall; its single
textbox (`stacked_vector`) is drawn by `DrawStackedVectorClipped` in `ui_renderer.c` as two x / y
component boxes, so the buffer, binding and editing path are unchanged (see `UI_MARKUP_SYNTAX.md`).

### UI style (surfaces, borders, spacing)

The full standard (colour roles, typography, spacing, component patterns, do/don't) is written down in [UI_STYLE_GUIDE.md](UI_STYLE_GUIDE.md); that guide is the single reference. This section describes the shared code that implements it.

The editor style is set once in the shared layer (`ui_palette.c/.h` palettes, roles and surface styles,
`ui_system.c` size and layout constants, `ui_metrics.h` pixel constants,
`ui_constructors.c`, `ui_loader.c`, `view_host_system.c`, `ui_renderer.c`):

- **Surfaces.** `ViewHost`/`View` use `UI_PALETTE_SURFACE_PANEL` (dark `panel_background`,
  no border). Panel views are one continuous sheet (`container_fill`, no border,
  `ui_section_padding` = 6 px) whose sections are transparent containers.
  Untitled containers are transparent layout boxes. Text-field rows and their labels are
  transparent; inputs use the `input` surface; buttons the `button` surface; destructive
  buttons the `danger` surface (`button_danger_fill`, set in every palette). Grouped field
  sections (PHYS, SHAPE, TREE, World Manager, COMP) are cards: the `card` surface, the CARD colour role (see
  "Colour roles"). Markup writes the repeated bundles as presets: `<View style="sheet">`,
  `<Container style="card">`, `style="section"` and `style="chip-grid"` (see UI_MARKUP_SYNTAX.md).
- **World colours.** The palette also owns the game world's colours (`world_background`, `world_cell_fill`,
  `world_cell_line`, `world_grid_line`, `world_axis_x/y`), read through `UIPalette_GetWorldColours`.
  `UniverseRenderer_Draw` fills the game viewport rectangle with `world_background` (the band below it
  stays `panel_background`, cleared in `DrawGameplayScreen`); `CreateNewWorld` seeds each world's default
  cell fill and line from the palette; `CellFillColour` in `world_renderer.c` is the one place a
  per-cell colour or tile will later override the default.
- **Colour roles.** Every control or surface picks a ROLE that pairs a fill with its text colour, and
  views never choose their own fills or text colours. `UIPalette_GetRoleColours(palette, role)` returns a
  `UIRoleColours { fill, text, border }`. Harbor values: SHEET (`container_fill` sage #78AA9E, ink #0A1418),
  HEADER (`header_fill` #9CC4B9, black), INPUT (cream #EFDDB8, `input_border` #1C3A43, ink), READONLY_INPUT
  (`readonly_fill` #CFC5A8, `readonly_border` #6E8F86, ink), INACTIVE (`inactive_fill` dark teal #3A665E,
  cream `text_on_dark`), CARD (also `inactive_fill`, cream `text_on_dark`; a distinct role so it can diverge later by adding a palette field back), ACTIVE (`button_fill` amber #DC9E46, ink) and DANGER (`button_danger_fill` coral
  #DA7560, ink). Markup surfaces map onto roles: `button` = ACTIVE, `danger` = DANGER, `card` = CARD,
  `inactive` = INACTIVE, `input` = INPUT, `container` = SHEET, `panel` = the dark panel background.
  The loader gives a `button`, `danger`, `inactive` or `card` surface its paired text colour
  (`UIPalette_GetSurfaceStyle`) and passes a card's text colour to every caption, title, `<TextField>` label and
  transparent note inside it; markup never sets a text colour itself. Context rule: an INACTIVE control inside a card
  resolves to the sheet fill with ink text (applied by `UIElement_ApplyRoleColours` from the `in_card` flag stamped at load), so OFF chips stay visible on the teal. `muted_text` (brown, #7C5721 in Harbor) is
  not a control role: it is only the x/y prefix and `unit` suffix colour on cream inputs. The old
  `toggle_on_fill` / `toggle_off_fill` entries were removed (ACTIVE / INACTIVE replace them).
- **COMP view.** The same continuous sage sheet as PHYS: Attached and Available are transparent sections
  under standard titles, two equal-height halves that each scroll on their own (kept so a long Attached list
  cannot push Available off screen). Cards are CARD, REMOVE is DANGER, ADD is ACTIVE.
- **Section titles.** `Label style="title"` is one standard element: a 4x16 px amber (`button_fill`) accent
  bar at the left edge plus the title in `text`, text starting 10 px from the bar's left edge
  (`UI_TITLE_*` in `ui_metrics.h`; `LabelData.accent_bar`). The PHYS view is one continuous sheet (the View carries
  `container_fill`; its section containers are transparent).
- **Panel headers.** `PanelShared_HeaderBind` styles the Entity / World Manager header: `header_fill`,
  no border, a 2 px coral rule along the bottom (`on_draw` hook), amber `button_fill` in multi-select.
- **Read-only fields.** The renderer draws every visible read-only text field (`UI_ELEMENT_TEXTBOX_O`
  with a fill and border) with `readonly_fill` / `readonly_border`, whether authored or locked at run time.
- **Text colours.** One dark ink, `text`, colours body text, section titles and `<TextField>` labels (tuned for
  AA contrast on `container_fill`); `header_text` (black) colours the Entity / World Manager header lines.
  The four built-in palettes are `static const` designated initialisers in `ui_palette.c`.
- **Scrolling containers.** `scroll="x|y|both"` on a `<Container>` clips and scrolls its content;
  `UI_ClampScrollOffsets` re-clamps the offset each frame and a y scrollbar is drawn on overflow.
- **Two-state colours.** Tabs, kind chips and bound text toggles all set
  `UIElement_ApplyRoleColours` with `UI_ROLE_ACTIVE` / `UI_ROLE_INACTIVE`: active = the ACTIVE role (amber + ink), inactive = the INACTIVE role
  (dark teal + cream).
- **Borders.** The renderer draws a border (inside the box, `border_weight` UI px, default 1) whenever
  `colour_border.a > 0`; constructors decide which elements carry one. The UI-borders debug
  overlay (F3) adds a faint outline to borderless elements. Bordered textboxes inset their
  text by the border weight + 4 px from each side.
- **Spacing.** Panel inset 6 px (root 5 + `ui_host_padding` 1), 6 px between a panel's
  top-level blocks (`ui_view_stack_spacing`), 3 px between controls inside a section
  (`ui_standard_stack_spacing`), titles one 16 px FONT_LARGE row (`ui_title_size`).

`<View>` and `<ViewHost>` default to fill/fill but now also honour authored
`width`/`height`/`size`/`offset`. The concrete magnitudes enter at the application-built
root and propagate down a fill chain:

```
panel->space (columns × rows, set by the application)
  -> UI_ELEMENT_ROOT        (view_host_system.c, AXIS_FILL both axes)
    -> <ViewHost> container  (fill/fill, fills the root)
      -> <View> container    (fill/fill, fills the host)
        -> <Container>       (e.g. width=hug / height=fill: hugs content, fills vertically)
          -> fields / buttons
```

Everything from the root down to the containers is `fill`, carrying the panel's size downward
in UI pixels (the renderer draws one UI pixel as `GetViewportUIPixelScale()` screen pixels); the containers then switch to `hug`
on one axis to size to their own content.

## UI Spacing and Offsets

`Spacing` combines a spacing vector, a number form (`NONE` or `PERCENT`), and a layout type. Active layout types include stacked, inline, stacked-wrap, inline-wrap, and normal/manual distribution.

`SPACING_NONE` does not distribute children. Its vector and number form are irrelevant, so use the shared preset:

```c
#define UI_SPACING_NONE ((Spacing){{0.0f, 0.0f}, NONE, SPACING_NONE})
```

The `Offset` mode still matters even for a zero offset. `OFFSET_FIXED` and `OFFSET_PERCENT` affect how positions are interpreted during layout, and dragging converts percentage offsets to fixed offsets before applying movement. Do not replace all zero offsets with one universal preset without considering that behaviour.

`SPACING_OVERLAYED` and `ALIGNED_CENTRE` are declared in the public types, but they do not currently have an active layout implementation. Treat them as reserved until their resolver behaviour is added.

## Collision Pipeline

`UpdateWorld` splits collision handling into DETECT and SOLVE (`src/engine/world/world.c`, `world_physics.c`, `world_contacts.c`; the pure solver is `include/world/contact_cache.h`):

1. `PhysicsUpdateJob` integrates, refreshes bounds and fills the occupancy store.
2. DETECT: `DetectContainerContacts`, `DetectSolidCellContacts` and `DetectCollisionPair` run the gates, SAT, sensor callbacks and collision markers once per contact, and write one cached contact each (`ContactCache`). Nothing is pushed here. A projectile pair is classified by `DamageSystem_QueuePair`, which queues a `HitEvent` on `World2d.hit_events` (an owner overlap is IGNORED: no contact at all).
3. DAMAGE: `ResolveSleepWakes` runs first (its late detection can queue hits too), then `DamageSystem_Update` drains `hit_events` immediately before the solve. Events whose source was already consumed are skipped.
4. SOLVE: `SolveWorldContacts` sorts contacts bottom-up, warm starts from last frame's impulses (matched by `ContactKey_*`), runs K sequential-impulse velocity iterations with accumulated clamped normal impulses and Coulomb friction, then a separate NGS position phase that moves bodies without changing velocity. Container and solid-cell contacts use the solver's immovable body slot 0. Only the container snaps to full depth; solid cells are ordinary soft static contacts. `ApplySolverResults` is the only place entities are written, and sleepers wake only on a real impulse.
5. `ClampEntitiesToContainer` (centre safety net), then `RecoverEntitiesFromAbsentCells`.

Tunables live in `ContactSolverConfig` (`ContactSolverConfig_Default()`); `PROF_PAIRS` times detection and `PROF_SOLVE` the solve.

## Components, Damage and Projectiles

Components live in sparse-set stores in `entity_registry.c`, keyed by `EntityId` (the `EntityComponentType` enum in `entity_components.h`): PORTAL, ROTOR, GEAR, RELATION, HEALTH, WORLD, SPRITE, DAMAGE, PROJECTILE, LAUNCHER. Adding a type means a header and source in `entities/`, an enum value, a union member, a store with Attach/Get/Remove plus the three generic dispatchers, and (if the COMP view can add it) a `command_system.c` arm and a COMP card. Releasing an id removes every component automatically. Use `EntityRegistry_AttachToPendingEntity` for an entity that has an id but is not in a world yet (it also applies the lifecycle hook), and `EntityRegistry_AssignIdWithDefaultHealth` for the common allocate-id-and-default-health case.

- `DamageComponent {amount, type}` is the give side (health removed per hit). `HealthComponent` is the receive side. `ProjectileComponent {owner_id, pierce_remaining, lifetime_remaining, recent_hits, template_id}` holds per-projectile data (pierce and `recent_hits` are reserved and unused so far). `lifetime_remaining` is the seconds left (0 = never expires, which is what a component attached from COMP gets). Neither adds a capability flag. Role mask, capabilities, constraints, shape and mass stay on `Newtonoid2d` or the projectile definition. The definition carries `lifetime_seconds` (BOLT = 2.0 s, the old 120 frames at 60 fps) and no longer has a speed.
- Projectile templates are data: `src/engine/projectiles/*.json`, loaded once into a runtime table in `combat/projectile_templates.c` (see "Projectile templates" below). `ProjectileDefinition` carries `DamageComponentParams` and `ProjectileComponentParams`. `SpawnProjectile` attaches both components after `AddObjectToWorld` returns the id and records `template_id` on the `ProjectileComponent`.
- `DamageSystem` (`system/entities/damage_system.c`) owns the rules. Only projectiles deal damage. A projectile skips its owner unless it has `ENTITY_CAPABILITY_AFFECT_OWNER`; every other target is hit. A projectile that hits a body is always consumed, even one with no Health. A defeated target is scheduled for deletion with delay 0.
- `LauncherComponent {aim_mode, aim_angle, muzzle_distance, projectile_type, cooldown, cooldown_remaining, recoil_factor, muzzle_energy, target_id}` (`entities/launcher.h`) makes an entity a shooter. **A Launcher is required to fire**: F on a selected entity without one fires nothing (`Launcher_Fire` logs a rate-limited info hint; nothing is attached automatically). It is added in COMP with defaults that fire along the body's local x axis (LOCAL, angle 0, automatic muzzle, bolt, no cooldown, full recoil, 0.32 J).
- Firing rules (`combat/launcher.c`). Every selected entity that holds a Launcher (and is not a projectile) fires once per F press (`TryHandleFireProjectile` in `world_system.c`), in selection-set order, each in its own world (any world, not only the active one) with its own aim, template, cooldown and recoil. Ids are snapshotted first and each is re-resolved through the generation-checked registry just before it fires; spawned bolts are never added to the selection. Selected entities without a Launcher are skipped silently, and the hint is logged only when none has one. Friendly fire is unchanged: a bolt may hit another co-firing shooter (a team/faction component is the intended future fix). `Launcher_ResolveFireDirection` picks the base direction from the anchor: LOCAL = the local x axis, CURSOR = towards the pointer (only inside the game viewport; `Launcher_ResolveCursor`), TARGET = towards `target_id`'s anchor (generation-checked, alive, same world, not self). An invalid cursor or target falls back to LOCAL. `aim_angle` then rotates the base direction counter-clockwise in every mode. The muzzle is `muzzle_distance` along that line from the anchor (0 = half the body size plus a gap). The shot is gated by `cooldown_remaining`, which `LauncherSystem_Update` (`system/entities/launcher_system.c`, called in `UpdateWorld` beside `PortalSystem_Update`) ticks down by the world step in seconds, so a paused world does not count down; a successful shot starts it.
- Projectile lifetime. `ProjectileSystem_Update` (`system/entities/projectile_system.c`) is a separate system called in `UpdateWorld` straight after `LauncherSystem_Update`, so it runs once per world step with the same delta time and freezes while the world is paused (a separate system, not an extension of the launcher one, because it ages projectiles, which need not have a launcher, and it consumes entities). It subtracts the step from each `ProjectileComponent.lifetime_remaining` (seconds) and, at `<= 0`, calls `DamageSystem_ConsumeSource`: the same rule as a spent hit (clear ALIVE, scheduled deletion with delay 0). The component is keyed by `EntityId`, so a projectile that crosses a portal keeps its remaining lifetime and is ticked by the one world that now holds it. Range has no field of its own: it emerges from the muzzle energy, the projectile mass, gravity, friction and the lifetime. A per-projectile drag coefficient is a possible later addition (not implemented).
- Shot physics. The projectile's velocity is the shooter's velocity at the muzzle point plus the launch velocity: `v_projectile = v_shooter + omega x r + direction * v_launch`, with `r` = muzzle offset from the anchor (the centre the physics rotates about) and `omega x r = (-omega * r.y, omega * r.x)` (`CalcVelocityAtPoint`). The launch speed comes from a fixed energy: `E = 1/2 m v^2`, so `v_launch = sqrt(2 * muzzle_energy / m_projectile)` (`Projectile_LaunchSpeed`; a template mass `<= 0` refuses the shot with a warning). `muzzle_energy` (joules, `> 0`, finite, the COMP Energy field) defaults to `LAUNCHER_DEFAULT_MUZZLE_ENERGY` = 0.32 J, which is `0.5 * 0.01 kg * (8 m/s)^2` and reproduces the old bolt speed of 8 exactly; a heavier template leaves slower for the same energy. The COMP Muzzle speed field shows `v_launch` for the current template (read-only). The shooter recoils by `delta_v = -recoil_factor * (m_projectile / m_shooter) * direction * v_launch`, using the actual launch velocity, so momentum stays conserved at any energy (more energy means a faster bolt and a harder push). `recoil_factor` (0 to 1, default 1, the COMP Recoil field, clamped on write) is the fraction of the physical reaction impulse applied: 1 conserves linear momentum, a lower value models venting or absorption, and 0 is recoilless (no recoil and no wake). A zero-mass or position-locked shooter takes no recoil; a sleeping shooter is woken (`WakeUp`) only when recoil is actually applied. There is no angular recoil because the muzzle lies on the aim line through the anchor (no torque).
- The aim indicator: `WorldRenderer_DrawSelectionHighlights` draws an arrow from the anchor along the next shot for each selected entity with a Launcher, using the same `Launcher_ResolveFireDirection` as firing, resolved in each shooter's own world.
- Environment rule: a projectile that touches a container wall or a solid cell is consumed (ALIVE cleared and deletion scheduled) by `DamageSystem_ResolveEnvironmentHit` instead of bouncing until expiry. No contact is emitted for it, so the solver and non-projectile wall or cell contacts are unchanged.

### Prefab "launcher" block and the shooter box

Prefabs (`src/engine/prefabs/*.json`, copied beside the exe by CMake and listed automatically by `entity_catalogue.c`) may declare an optional `launcher` object under `components`. `ParseLauncherComponent` (`entity_prefab_loader.c`) reads it into `EntityCreateParams.launcher_params` and sets `CREATION_COMPONENT_LAUNCHER`; `EntityFactory_Create` then attaches it with the same attach helper as Health (a failure unwinds like the other components). Every key is optional and missing keys come from `LauncherComponent_DefaultParams()` in `launcher.c`, the one place defaults live (COMP ADD uses it too):

| Key | Meaning | Default / invalid handling |
| --- | --- | --- |
| `aim_mode` | `"local"`, `"cursor"` or `"target"` (case-insensitive) | LOCAL; unknown value logs a warning and uses LOCAL |
| `aim_angle` | Angle in radians | 0 |
| `muzzle_distance` | Muzzle offset; `<= 0` means automatic | 0 (auto) |
| `projectile` | Template name, resolved by `Projectile_TypeFromName` against the loaded template table (`combat/projectile_templates.c`), e.g. `"bolt"` or `"slug"` | BOLT; unknown name logs a warning and uses BOLT |
| `cooldown` | Seconds, `>= 0` | 0 |
| `recoil_factor` | 0 to 1 | 1.0; out-of-range logs a warning and is clamped |
| `muzzle_energy` | Joules, finite and `> 0` | 0.32 (`LauncherComponent_DefaultParams`); a non-finite or non-positive value logs a warning and uses the default |
| `target_id` | Runtime-only | Logs a warning and is ignored |

A wrongly typed value or a launcher that fails `LauncherComponent_Initialise` logs and skips the component; the entity is still created. `shooter_box_0` is a 1 x 1 box (same physics values as `textured_box_0`, no sprite) with `health` max 3 and a LOCAL-aim bolt launcher with a 0.25 s cooldown, full recoil and `muzzle_energy` 0.32 J. After adding a prefab file, re-run `cmake --build` (the copy runs on every build); no re-configure is needed.

### Prefab "flags" block (entity-level metadata)

A prefab may carry an optional top-level `flags` object (a sibling of `components`) that overrides the metadata every new entity starts with. Every key is optional and uses the same names as the projectile templates and the FLAGS tab:

| Key | Meaning |
| --- | --- |
| `roles` | Array of role names (`wall`, `newtonoid`, `projectile`, `effect`, `camera`). REPLACES the default role set (`newtonoid`) |
| `collides_with` | Array of role names. REPLACES the default collision mask (wall, newtonoid, projectile) |
| `capabilities` | Array: `damageable`, `velocity_aligned`, `affect_owner`, `sensor`. Added to the entity's capabilities |
| `constraints` | Array: `pinned` (alias `position_locked`), `static`, `no_contact_response`. Added to the entity's constraints |
| `visible`, `selectable` | Booleans, both default `true`. `false` clears that status flag |

The block is applied in `EntityFactory_Create` BEFORE the components attach, so a component's own flags (a portal's pin and sensor, a health's damageable) are added on top. A malformed `flags` block (an unknown name, a wrong type) rejects the prefab, like any other malformed block. `building_0` is the reference: a static `wall` with no sprite.

```json
{ "flags": { "roles": ["wall"], "constraints": ["static"], "selectable": false } }
```

### Sprite and material components

A `SpriteComponent` (`entities/sprite.h`) is a standalone image drawn in its own rectangle (`size`, `offset`, optional `upright` billboard) INSTEAD of the polygon. Its texture is optional: with none the entity keeps drawing its polygon, and `SpriteComponent_HasTexture` is the single test drawing, culling, picking and the upright collision height use. Prefab `sprite` block / scene `sprite` body: `texture_path` (prefab) or `texture` (scene), `size`, `offset`, `tint`, `upright`. COMP SPRITE: Texture path (empty clears it; a path that does not load is refused), UPRIGHT, Size and Offset. Adding SPRITE attaches a blank sprite sized to the entity's bounds.

A `MaterialComponent` (`entities/material.h`, `ENTITY_COMPONENT_MATERIAL`) textures the entity's own surfaces. It holds up to `MATERIAL_MAX_SLOTS` (4) slots inline (a fixed array and a count, so it stays a plain struct copied byte for byte). Each slot has a texture, tint, `mapping` and `tile_size`, and covers surfaces: `TOP` (the footprint polygon: a roof or a flat face), `ALL WALLS`, and specific walls as a 64-bit mask (wall *i* is footprint edge *i*, vertex *i* to *i + 1*; `MAX_SHAPE_VERTICES` is 64). Surfaces are derived from the footprint, so no face list is stored. `Material_SlotForSurface` resolves a surface: the LAST covering slot wins. A winning slot with a texture textures the surface (coloured by its `tint`); one with no texture paints it in its `colour` (alpha 0 = none); a surface with no covering slot, or whose slot has neither, keeps the entity's fill colour. So the entity's `fill_colour` / `line_colour` are its base look, which every entity has for free, and a MATERIAL overrides surfaces on top of it (per-face colours are untextured slots). Removing a footprint vertex would shift later wall numbers; nothing removes vertices today.

Mappings: **STRETCH** (one copy over a flat face's local bounds, or one per wall), **TILE** (every `tile_size` world units: from the corner of the local bounds on a flat face; along the perimeter and up from the ground on walls, so tiles continue round corners) and **WRAP** (walls: one copy once round the whole perimeter and up the full height, seam at the first vertex; a flat face maps as STRETCH). Textures are fixed to the body (coordinates come from LOCAL vertices), so they move and turn with it.

Drawing: a flat textured TOP goes through `DrawTexturedPolygonInWorld` (ear-clipped by `Polygon_Triangulate`, shared with the plain fill; each triangle subdivided under a tilted camera; out through `Gfx_DrawTexturedTriangle`), with the outline on top and transparent texels showing what is beneath. On an extruded entity under a tilted camera each wall resolves its own slot (`DrawExtrudedWalls` takes one optional `ExtrusionTexture` per wall), is projected as a grid of points at their own heights, and its tint is darkened by the same sun shade as a plain wall; the roof is TOP drawn with the raised matrix. A sprite with a texture replaces the whole body, material included. Selecting an entity that has a MATERIAL labels each wall with its number (half way up the wall on a building under a tilted camera).

Scene `material` body and prefab `components.material`: `{ "slots": [ { "texture" (scene) / "texture_path" (prefab), "mapping", "tile_size", "tint", "colour", "top", "all_walls", "walls": [0, 2] } ] }`; every key is optional and `top` / `all_walls` default to true. A slot texture that fails to load keeps the slot without one (warned); a fifth slot is dropped (scene, warned) or rejects the prefab. A sprite saved with the old `"mode": "fill"` loads as a one-slot material covering TOP and ALL WALLS. COMP shows a LOOK section first for every entity (Fill and Line, the base colours, and Line width: the outline width in screen pixels, `Newtonoid2d.line_width`, 0 = no outline, up to `NEWTONOID_MAX_LINE_WIDTH` = 8, default 1; the scene file writes `"line_width"` only when it is not 1). **Emissive** (`Newtonoid2d.emissive`, 0 to `NEWTONOID_MAX_EMISSIVE` = 2, default 0): how brightly the body glows whatever the light. Above 0 the body is drawn unshaded in its own colours (`SceneLight_Unlit`: no sun, darkness or point lights) and kept out of the darkness at that brightness (light map masks: `AddEmissiveMask` for the top or roof, triangulated; the walls through `ExtrusionLook.emissive`), 1 = its own colours, 2 = twice as bright, which bloom spreads. It lights nothing else: as in standard engines, the light component illuminates and the look emits, so a lamp is both (the shipped `lamp_0` prefab has `"emissive": 1.5` and a point light). Saved as `"emissive"` only when set; prefabs may set a top-level `"emissive"` (0 to 2). Sprites are not masked yet. Prefabs may set a top-level `"line_width"` (0 to 8; out of range rejects the prefab; the shipped prefabs use 2), carried as `Newtonoid2dParams.has_line_width` / `line_width` and applied in `entity_factory.c`; projectile templates take the same key (invalid warns and keeps 1). The width applies to the top and roof outlines and to an extruded solid's silhouette and creases; shadows, debug gizmos and the Geometry Edit wireframe stay 1 px. The authored width is the width at the reference scale (zoom 1, at the camera focus); on screen it scales with how large the entity is drawn (`EntityLineWidthOnScreen` in `world_renderer.c`, using `ScreenScaleAtPoint` from `draw_primitives.h` at the entity's anchor: the same pixels-per-unit measure that sizes standing sprites, so zoom, world scale and perspective depth all count, but ground foreshortening does not), clamped to at most `LINE_WIDTH_MAX_GROWTH` (2) times the authored width and at least the Min line graphics option (1 px by default). Outlines use round joins (`Gfx_DrawJoinedLine` / `DrawTransformedJoinedLine`: a dot as wide as the line at each end, from `GFX_ROUND_JOIN_MIN_WIDTH` = 1.5 px up), so thick edges meet without the open wedge a flat-ended line leaves at a corner, including where the roof outline meets the wall edges. Colour fields take `#RRGGBB`, `#RRGGBBAA` or a palette name (`Colour_ParseText` in `colour/colour.h`: ink, parchment, olive, terracotta, teal, axis_x, axis_y, light_grey, grey); prefabs and projectile templates accept the same strings. Generated textures: a texture path starting with `@` is made by the texture registry instead of read from a file, so any material slot, sprite or tile can use it and it saves by name. `@grain` (or `@grain:<amount 0..1>`, default 0.25) is a 64 x 64 tiling white texture with darker speckle, point-filtered and repeated: with a tint it gives a grainy surface of that colour that is fixed to the surface (texture grain, chosen per entity, unlike the style's screen grain); with TILE mapping one grain is `tile_size / 64` world units. COMP MATERIAL: one card per slot (Texture, Colour (empty = none), Tint, STRETCH / TILE / WRAP, Tile size, TOP / ALL WALLS, Walls such as `0, 2-3`) with REMOVE, and + ADD SLOT; they edit the primary entity only. Adding MATERIAL attaches one blank slot covering TOP and ALL WALLS.

### Extrusion component (buildings)

An `ExtrusionComponent` (`entities/extrusion.h`, `ENTITY_COMPONENT_EXTRUSION`) gives a polygon entity a visual `height` in world units. It is purely visual: the collider, spatial map and everything else stay the flat footprint, and the height gate uses `height`. Under a flat top-down camera the entity draws as it always did. Under a tilted (projective) camera `DrawNewtonoids` queues it with the standing sprites and draws it as a solid in depth order.

**Profiles.** The solid is a stack of RINGS (`Extrusion_BuildRings`): each ring is the footprint scaled about its area centroid and lifted to a height, faces join each ring to the next along every footprint edge, and the top ring (when it has any size) is the roof. A `profile` preset generates the rings: **BOX** (straight walls; older files and prefabs), **TAPER** (straight sloping walls to the footprint scaled by `top_scale`, 0 .. 1; 0 is a pyramid or cone), **DOME** (a quarter circle closing to a point) and **SPHERE** (a half circle from a point on the ground to a point at the top). Curved profiles use `segments` bands (2 .. 12, default 6). On a round footprint (a many-sided polygon) domes and spheres look round; on a square one they are square.

**Drawing.** `DrawExtrudedProfile` builds the ring mesh, culls back faces (a face is front-facing when its screen winding matches the ground footprint's, which always faces the camera) and draws the rest far to near, which is exact for a convex solid. Each face is shaded from its 3D normal: a vertical face gets the wall shade (the light's ambient, plus strength when it faces the sun), an upward face blends toward the plain fill colour, so an unlit scene shows no shading. After the faces, the silhouette is outlined in the line colour, plus every crease of a straight-sided solid (a curved solid's inner edges are not outlined); drawing the lines last stops nearer faces breaking them into dashes. With Geometry Edit on, the selected solid also shows its full ring mesh as a cyan wireframe (`DrawExtrudedProfileWireframe`, gated by `GeometryEditor_ShowsWireframe`), separate from its line colour. Material textures follow the profile: u along the ground perimeter, v along the profile's arc length. The roof is the top ring drawn with the matrix raised to its height. `ExtrudedProfileHitTest` picks exactly the drawn shape (roof and front faces). Limits: there is no depth buffer, so two solids that interpenetrate overlap in draw order instead of cutting into each other; concave footprints can show a back wall through a front notch.

The camera lifts a point with a `height column` (`Camera_GetHeightColumn` in view units, scaled per world by `ResolveWorldHeightColumn`): a point of height h projects from `M * (x, y, 1) + h * column` followed by the usual divide, so raising a whole ring is just adding `h * column` to the matrix's translation column (`RaiseMatrix`). An entity with a textured sprite keeps drawing its sprite; extrusion applies to entities drawn as their polygon.

Prefab: `{ "components": { "extrusion": { "height": 2.5, "profile": "dome", "segments": 8 } } }` (positive, finite height; optional `profile` box / taper / dome / sphere, `top_scale` 0 .. 1, `segments` 2 .. 12). The scene file writes the same keys. COMP view: an EXTRUSION section with BOX / TAPER / DOME / SPHERE chips, Height, Top scale and Segments (a new extrusion is a one-unit BOX). Selecting an entity with a MATERIAL labels its walls half way up the solid, pulled in to the profile there.

### Height gate (2.5D collisions)

Collision stays 2D on the footprint polygons. Each body also has a height: `Newtonoid2d.z` (base above the ground, >= 0) and `vz` (vertical speed). A body spans `[z, z + visual height]`, where the visual height is its extrusion height, else its upright sprite's `size.y`, else 0. `DetectCollisionPair` rejects a pair whose spans do not overlap, before SAT and every gameplay hook (sensors, damage, sleep carry), so a pair apart in height is as if it never met. Ends count as touching, so bodies on the ground (`z = 0`, the default) always overlap and existing scenes behave exactly as before. Container walls and solid cells are full height.

**Motion.** `CalcVectors` integrates an airborne body's height (`IntegrateHeight`) under the world's `height_gravity` (default `NEWTONOID_HEIGHT_GRAVITY`, 9.8), separate from the world's in-plane `gravity`. Each body's `gravity_scale` (default 1) multiplies both: 0 ignores gravity (a balloon, or a dart that flies flat from an elevated launcher), 0.5 floats, negative pulls the other way. World Manager PROPS shows the two as Grav. plane and Grav. height; PHYS shows Grav. scale. Saved as the world's `height_gravity` (absent in older files: 9.8) and the entity's `gravity_scale` (written only when not 1). Prefab `physics` and projectile templates take an optional `gravity_scale`. Reaching `z = 0` stops the vertical motion and sets the transient `ENTITY_STATUS_FLAG_LANDED` for that step; an airborne body never falls asleep. Pinned and static bodies do not move in height.

**Arcing shots.** `LauncherComponent.elevation` (radians, 0 to `LAUNCHER_MAX_ELEVATION`; prefab key `elevation_degrees`, scene key `elevation`) splits the launch speed into `ground = v cos(e)` along the aim and `vz = v sin(e)`. A projectile that lands is consumed by `ProjectileSystem_Update` through `DamageSystem_ConsumeSource`, the same rule as a hit or an expiry. `mortar_0` is a static launcher firing bolts at 45 degrees (about 6.5 units of range at the default energy).

**Drawing.** An airborne body (`z > 0`) draws its footprint as a translucent shadow on the ground, then its polygon or sprite raised by `z`: `RaiseMatrix` with `HeightColumnForDrawing`, which is the camera's height column under a tilted camera and straight up the screen under a flat one. Every airborne body (any kind: polygon, flat or standing sprite, building) joins the depth-sorted queue with the standing sprites and buildings (`EntityDrawItem` in `world_renderer.c`), so it draws over the ground and in depth order with them; top-down, equal depths sort by height. View culling widens by the body's top height (`z` plus a building's height), so a raised body whose footprint is just off-screen still draws. The collider, gizmos and selection highlight stay on the ground, where physics tests them. The standing-sprite and extrusion picker test the raised shape; a flat raised body is picked by its footprint.

**Editing and saving.** PHYS shows Height (`z`) and Vert. vel. (`vz`), both editable; setting a height drops the body unless it is pinned or static. LAUNCHER shows Elevation in degrees (clamped 0 to `LAUNCHER_MAX_ELEVATION`). The scene file writes `z` and `vz` only for a body off the ground or moving vertically; older files read them as 0.

### Per-world render style

The world layer is drawn through a low-res pass (`system/post_process.h`): a small render target at `pixel_size` window pixels per retro pixel, enlarged with point filtering and quantised / dithered by `resources/shaders/post_process.fs`. The global style (picked in the Visual panel's STYLES tab) is the default. **Look editor** (`look_editor.c/.h`): the Visual panel (`visual_panel.xml`, the lower host of the left column) has, after CAMERA and GRAPHICS, the tabs **STYLES** (a `< NAME >` dropdown row for the style and one for the effects preset, each with a Name field and SAVE AS), **LOOK** (the live style's values, one card per shader stage in one scrolling column) and **EFFECTS**. The Visual panel loads the markup and hands the look editor its bindings (`LookEditor_ResolveBinding`), its view host (`LookEditor_Register`) and a per-frame refresh (`LookEditor_Refresh`). Each side column is split evenly between its two hosts (`visual_panel_height_factor` / `utility_panel_height_factor` 0.5), and nothing is docked under the game viewport. Each card reads kind, then amount, then shape (the dither pattern before its amount; see UI_STYLE_GUIDE.md "Card order"), and dropdown buttons carry the dropdown mark (`Dropdown_MarkButton`; the COMP cards' fold marks are the same family, `UIIcon_DrawFold*`). A number or colour field whose setting has no effect with the live values is **dimmed** (`TextBoxData.dimmed`, drawn in the read-only look but still editable) from its table row's `active` function, the same rule that lights choice chips: the dither scale while there is no dither, the levels while a palette replaces them. What the tabs show is always what is applied: OFF is the neutral values (`POSTFX_PARAMS_NEUTRAL`; there is no separate on / off switch, the pass simply skips a neutral look, `ParamsActive`), so an edit made from OFF starts from neutral. **Dropdowns** (`system/ui/dropdown.h`, `dropdown.xml`): one shared list that opens under its button (above it when there is no room below) on its own view host over the button's panel viewport, drawn over every panel and hit-tested first (`Dropdown_GetRoot` heads the input roots); its width is the button's and its height hugs the items up to the panel (a longer list scrolls). Hovering an item reports it (`on_hover`), clicking picks it (`on_pick`), and Esc or a press anywhere else closes it (`on_cancel`). The look editor uses it for the style and preset pickers, the palette and any choice row whose markup has a single button `style_<key>` / `fx_<key>` instead of chip slots (today the dither pattern). Every list previews live: on opening, the look is kept (`Look_TakeSnapshot`: values and base entries); each hover puts it back and applies the hovered item, a pick keeps it, a cancel puts it back. `<` and `>` beside a picker or the palette step through the entries. Chips stay for short choices (2 to 4). The picker button shows the **base** entry (`PostFX_GetBaseStyle` / `PostFX_GetBaseEffects`: the one the live values were last set from), marked `*` while they are edited (`PostFX_StyleEdited` / `PostFX_EffectsEdited`); picking it again applies it afresh, dropping the edits. A choice chip is lit only while its choice is in effect (`PostFxField.active`, for example the dither type only while the dither has strength). Every number of the SETTINGS and EFFECTS tabs is a **slider field** (`UISlider` in ui.h, set up from the table by `UIElement_ConfigureSlider`; a mode of the ordinary textbox, so its label, binding and unit stay): a band across the box from the neutral value to the current one (amber while "on", dimmed for values that only shape an effect); dragging scrubs the value relative to where the press began (the box width is the whole range, Shift for a tenth); a plain click toggles it between neutral and the last other value (or the row's `on_value` the first time); Ctrl+click types a value. Rows whose `on_value` is `POSTFX_DRAG_ONLY` (spacing, size, scale, angles, thresholds, P1 .. P4) do not toggle: a click types instead. Picking a choice that is not in effect switches its controlling number on (`PostFxField.switch_key`: BAYER 4 sets the dither strength), and picking a style or preset forgets the sliders' remembered values. Input lives in ui_input.c (`Slider_*`), drawing in ui_renderer.c (`DrawSliderBarClipped`). **SAVE AS STYLE** (`StyleCatalogue_Save`) writes the live values to styles.json under the typed name (lower-cased, spaces as `_`; a style of that name is replaced in place and keeps its label, otherwise it is added at the end), writing only the settings that differ from neutral (numbers rounded to 4 decimals) and its palette by the name of a file palette with the same colours, or a new palette under the style's name. The file is rewritten one palette or style per line, the catalogue reloads (the other styles keep their indices) and the saved style is chosen. Debug builds read and write the source tree's styles.json (`RESOURCE_SOURCE_DIR`, as for the shaders), so the build's resource copy does not overwrite a saved style. The **EFFECTS** tab shows the live effects through the effects table (`fx.<key>` bindings, chip slots `fx_<key>_<n>`). The STYLES tab has a second picker under the styles for **effects presets** (dropdown, Name, SAVE AS EFFECTS). look_editor.c has one implementation for both value sets (`Values_*`) and both pickers (`Picker_*`). **Look settings:** a style (`PostFxParams`) has, in shader order: Pixels (`pixel`, `pixel_aspect` 0.25 to 4, `sampling` sharp / soft, `chroma` aberration), Tone (`exposure` stops, `brightness`, `contrast`, `gamma`, `toe`, `shoulder`), Colour (`saturation`, `vibrance`, `hue` degrees, `temperature`, `tint`), Split tone (`shadow_colour`, `highlight_colour`, `split`, `split_balance`), Haze (`haze`, `haze_colour`, by height on screen), Colours (`levels`, `levels_r/g/b`, and `quantise` colour / brightness, shown as Match by, which also says how colours are matched to a palette), Dither (`dither` strength, `dither_type` bayer / noise / halftone / lines / crosshatch, `dither_matrix` the Bayer grid 2, 4 or 8 (a power of two, `PostFxField.power_of_two`, snapped by the clamp; the old `bayer2` / `bayer4` / `bayer8` names still load), `dither_scale`, `dither_rate` changes per second, `dither_angle`), Edge lines (`edge`, `edge_threshold`, `edge_colour`) and Grain (`grain`, `grain_size`, `grain_colour` mono / colour, `grain_rate` new patterns per second: 60 every frame, lower for a stop-motion flicker, 0 one fixed pattern on the screen). Every setting is one row of the settings table (`PostFX_Fields` in post_process.c: styles.json key, kind number / choice / colour, offset, range): `PostFX_ClampParams`, the catalogue's loader (`ReadSettings`), the catalogue's saver, the LOOK tab (`style.<key>` bindings, chip slots `style_<key>_<n>`) and `PostFX_ParamsEqual` all read it, so a new setting is a table row, a struct member, its shader step and its LOOK field. Every key is optional in styles.json and defaults to neutral (`POSTFX_PARAMS`), so older styles look as before. SOFT sampling draws a retro layer at twice the density and the shader averages each 2 x 2 block (`layer_block`); pixel aspect is done in the shader by snapping where it samples. The shader's new values are packed four to a vec4 (`SetLookUniforms`). The styles come from the style catalogue (`system/style_catalogue.h`, loaded on first use from `resources/styles.json`; OFF is built in at index 0, the file's styles follow in list order, and a missing or invalid file falls back to built-in 16-BIT and 8-BIT). A style is a catalogue index in memory and its name in files. A style may name a palette from the file's `palettes` map (2 to 16 colours, any `Colour_ParseText` form) with `quantise` `colour` (each pixel becomes the closest palette colour, after a Bayer offset scaled to the palette spacing; replaces Levels) or `brightness` (brightness runs smoothly along the palette in list order: sepia, duotone); the shader receives `uPalette[16]`, `uPaletteSize` and `uPaletteMode`. The catalogue keeps the parsed palettes (`StyleCatalogue_PaletteCount` / `StyleCatalogue_GetPalette`, label = name in upper case), and the LOOK tab's Colours card has a `< NAME >` row (`Palette_*` in look_editor.c): the name opens a dropdown of NONE and the palettes in file order, and `<` `>` step through them; the name is found from the live colours (CUSTOM when they match no palette) and is lit while a palette is in effect. The old `palette_mode` key (`ramp`) is still read as `quantise` `brightness`. The **effects** (`PostFxEffects`) are one set over the whole world view, independent of the style, built from low-level settings described by a second settings table (`PostFX_EffectsFields`; the table code, `PostFX_ClampFields`, `PostFX_FindField`, the catalogue's `ReadFields` / `AddFields`, serves both): Pattern (`pattern` none / lines / grid / dots, `pattern_spacing`, `pattern_thickness` px, `pattern_angle`, `pattern_dark`), Mask (`mask` columns / slots, `mask_width` px, `mask_strength`), Vignette (`vignette` strength, `vignette_radius`, `vignette_falloff` power, `vignette_roundness`), Warp (`curve`, `corner`), Glow (`bloom` strength, `bloom_threshold`, `bloom_size` passes), Cel (`cel_bands`, below 2 off) and Custom (`custom` off / on, `custom_p1` .. `custom_p4`). A strength of 0 turns its effect off (`POSTFX_EFFECTS_NEUTRAL` is every effect off). Effects presets are the `effects` array of styles.json (`EffectsCatalogue_*` in `style_catalogue.h`, OFF built in at index 0; shipped: CRT, SCANLINES, VIGNETTE, BLOOM, CEL, the old effects at their old values). A style may name one (`"effects": "crt"`): choosing that style also applies it, while a style that names none leaves the chosen preset. `settings.json` stores the chosen preset by name (`effects`); edited effects are not saved until SAVE AS EFFECTS. The screen steps (pattern, mask, vignette and warp; the shader receives them as `uPattern`, `uScreen`, `uVignette` and `uWarp`) run on every layer in window pixels: CRT scanlines are LINES at spacing 3, thickness 1, dark 0.22, and an aperture grille is COLUMNS at width 1, tint 0.05; while any is on (`PostFX_EffectsUseScreen`), an OFF layer is drawn through the shader at full resolution, and outside the screen the colour goes black but keeps its alpha, so a world in its own layer does not paint over the others. Cel is not a shader step: the renderer copies `PostFX_ActiveCelBands()` into `SceneLight.shade_bands` for each world, and `ProfileFaceShade` snaps each wall face's shade to that many tones between ambient and full brightness. Shipped styles: 16-BIT, 8-BIT, GAMEBOY, PICO-8, CGA, SEPIA, 1-BIT, AMBER, PHOSPHOR, BLUEPRINT, VIRTUAL BOY, THERMAL, C64 and DUOTONE. The World Manager FLAGS tab (`wm_style_0` .. `wm_style_25`, INHERIT first) holds one chip slot per possible style; C fills the labels and hides the unused slots, and each chip is highlighted by a query binding (`PanelShared_SetupBoundChip`). A world can carry its own: `World2d.style_id` is 0 to inherit (the parent world's style, else the global one) or 1 + a catalogue index (1 OFF, 2 the first file style, ...); `Universe_ResolveWorldStyle` returns the effective id. Set it in the World Manager, FLAGS tab, Render Style chips (applies to every selected world; the root world has no style).

**The camera in 3D** (`camera.h`, maths in `math/cvectors3d.h`): the tilted camera is an exact pinhole camera, so its orbit settings (focus plus `focus_height`, rotation, zoom, tilt, distance) also give a 4x4 view-projection (`Camera_ViewProjection`: source-space x, y and height z, Z up, to OpenGL-style clip space; a flat camera is orthographic top-down), point projection (`Camera_ProjectPoint3d`) and screen rays (`Camera_ScreenRay`), all in our own code (no raylib camera). `Camera_VerifyProjection` runs at start-up and logs how closely they match the 2D ground mapping (`CAMERA 3D: ...`). This is the base of the 3D engine (`.agents/tasks/3d-engine-plan.md`). **The 3D view** (`Camera2d.view_3d`, the CAMERA tab's 3D chip): `UniverseRenderer_Draw` hands the worlds to `UniverseRenderer3d_DrawWorlds` (`world_renderer3d.c`), which builds each world's geometry in world-local coordinates (z up) and draws it through `gfx3d.h` (`gfx3d_raylib.c`, shader `lit_solid3d.vs` with the 2D view's `lit_solid.fs`): depth-tested triangles, lit per pixel by the world's sun, ambience and point lights. Each world is placed by its local-to-root matrix through `Camera_PixelProjection`; nested worlds' present cells are flat tiles (runs merged), extruded entities are solids from their rings, others flat faces (lifted 0.01 so the ground does not hide them), emissive bodies unlit. The light map is skipped (the shader lights every surface). Outlines and nested worlds' grid lines (thin between present cells, a bold border) are window-pixel lines drawn by their own shader (`line3d.vs` / `.fs`, `Gfx3d_DrawLine`): widened in screen space, depth-tested and pulled a hair toward the camera, so solids hide what is behind them. A solid's outline is its bottom and top rings plus a line up each real footprint corner (a turn above 25 degrees), so round solids get no stripes. Materials and tile textures paint the 3D surfaces with the 2D view's own rules: the wall texture coordinates are measured once per solid by `ExtrusionTexCoords_Measure` / `_Face` (draw_primitives.h, shared with `DrawExtrudedProfile`), and the slot lookup, TOP coordinates and wall form are `WorldRenderer_LookSlotForSurface` / `_TopTextureCoords` / `_FaceFromSlot` (world_renderer.h). Sprites replace the body as in 2D: flat on the ground, turned with the body, or upright as a billboard standing on its feet and turned to face along the view (the camera's screen-right in the world's local space). Clear texels are discarded (`lit_solid.fs`), so a sprite's transparent corners do not hide what is behind them in the depth-tested 3D view (the 2D view writes no depth, so it looks the same). The universe grid and axes are drawn first, culled to the camera's view box like the 2D grid, with depth writing off (`Gfx3d_SetDepthWrite`), so worlds' floors and solids paint over them as in 2D. **The root world's floor** is drawn first, under everything: one quad over the visible universe in the background colour, lit by the root world's lights, with depth writing off like the grid drawn on it. **Ground shadows in 3D** (`DrawLitGround3d`) use the same regions as the 2D view as multi-pass lighting: a world's floor is drawn lit without the point lights some solid of the world blocks (`Lighting_LightCastsShadows`); then per blocked light its shadow regions are marked in the target's alpha (`Gfx3d_SetBlend(GFX3D_BLEND_MARK_SHADOW)`, drawn a hair nearer, `uDepthPull` in `lit_solid3d.vs`), the floor is drawn again lit by that light alone and added outside the marks (`ADD_UNSHADOWED`: source x target alpha + target), and the marks are cleared (`CLEAR_SHADOW`). So a shadow takes away exactly that light's share of the floor however many shadows overlap, and the ambience and other lights stay. Airborne bodies drop their translucent footprint straight down, as in 2D (`DrawDropShadows3d`). Limits: shadows fall on the floor only (not on walls, flat bodies or other solids); a target without an alpha channel shows no shadows; the sun casts none (it has no elevation). Shadow maps (shadows on everything) are planned for later.

**3D worlds** (`world/world3d.h`, `world3d.c`; bodies in `physics/body3d.h`). A 3D world is an ordinary world (`World2d`: grid, frame, flags, mode, components, World Manager, saving) whose `kind` is `WORLD_KIND_3D` (`world/world_kind.h`) and which owns a heap `World3d` (`World2d.world3d`, made by `World3d_AttachToWorld`, freed by `DestroyWorld`) holding its rigid bodies and solver state; the world loop dispatches on the kind (`World3d_Update` instead of `UpdateWorld`, in `UpdateWorldSimulation`). A `Body3d` is a sphere, a box or a hull (a convex prism: a footprint of up to `BODY3D_MAX_HULL_POINTS` (16) corners extruded straight up, the 3D form of a 2D footprint and extrusion height): position (its centre of mass), orientation (`Quaternion3d`), linear and angular velocity, inverse mass and the inverse inertia tensor about its own axes (`Body3d_Make`: solid sphere 2/5 m r^2, solid box m/3 (b^2 + c^2); a hull's footprint is replaced by its convex hull, moved so its area centroid is at 0, 0, and its full tensor is integrated from the footprint's second moments, with the x-y product of inertia for an unsymmetric footprint), restitution, friction, `sensor`, sleep state and colours. The surroundings come from the world's grid: the floor z = 0, the border as four upright walls of unlimited height, and every solid or absent cell as a block `WORLD3D_BLOCK_HEIGHT` (1) tall (`World3d_IsBlockCell`); block faces against other blocks are closed, so bodies slide over seams. Gravity is `(0, gravity, -height_gravity)`: the 2D world's two pulls. **The step** is fixed (1/60 s from an accumulator, at most 4 per frame; a debug step of a paused world runs one) and follows the 2D solver's structure, sharing its settings (`ContactSolverConfig_Default`, with 8 velocity iterations instead of 4) and its warm-table hash (`ContactWarm_Hash`): gravity (awake bodies), detect (sleepers included; contacts keyed by pair or static part and the feature), wake, touch events, bounce targets measured before any warm start, warm start, velocity iterations (two-tangent friction clamped to the Coulomb cone, accumulated normal impulse >= 0, restitution only above the threshold, materials combined by geometric mean), NGS position iterations (linear, by projection) over the contacts with an awake body, integrate, store the warm table (unsolved contacts keep their stored impulses), sleep. Collision: sphere against sphere, planes, boxes and hulls (the exact nearest point of the prism in its own axes); a box's or hull's corners against planes; and any two of box, hull and block as convex polyhedra (`CollidePolyhedra`; every solid is a prism, a box a four-sided one) by separating axes: every face normal of each and the cross products of their edge directions (n + 1 per prism; near-parallel pairs skipped); a face axis clips the incident face to the reference face's sides, keeps the points below it with stable ids and reduces them to four (deepest, furthest from it, widest on each side); an edge axis gives one contact at the closest points of the two support edges; faces preferred; a block's closed faces can neither be the contact face nor give the push. **Sleeping** (islands, the 2D engine's time to sleep `NEWTONOID_TIME_TO_SLEEP`, slower speeds `WORLD3D_SLEEP_LINEAR_SPEED` / `_ANGULAR_SPEED` of 0.05 because 3D bodies roll): bodies joined by solved contacts sleep together once all have been slow that long; a sleeper is not moved or solved, and wakes (the 2D engine's wake events) when an awake body touches it, when it is embedded deeper than the wake depth, or when it touches nothing (support lost), repeated until the wake has run through the pile. **Events** (`World3d_Events`, refilled each `World3d_Update`): a touch (body with body, floor, wall or block: a contact key without its feature) that begins or ends, with the begin's fastest closing speed, point and normal. **Sensors** (`Body3d.sensor`): their touches are detected and reported, never solved. Checked headless (`.agents/tasks/3d-engine-phase3/world3d_test.c`, which links only the 3D physics files): a stack of four cubes and a 10-cube pyramid come to rest, a tumbling plank settles flat, nothing leaves the world; 480 steps of 11 bodies take 11 ms; a square hull's inertia equals the box's; 16-sided discs dropped tilted and stacked three high come to rest flat; the stack falls asleep (0 contacts solved), wakes when a sphere lands on it and sleeps again; a dropped sphere reports a floor touch at 6.37 u/s (sqrt(2 g h) = 6.4); a sphere rolls through a static sensor box undeflected with a begin and an end; a cube asleep on a block wakes and falls when the block's cell stops being solid. Drawing: both views draw a 3D world's present solid cells as blocks (top and open sides in the tile's colour or texture, top edges in the grid line colour) and its bodies (boxes with their edges, hulls with their caps, sides, rims and real corners, spheres as 16 x 10 bands) through `gfx3d.h` in the world's lighting: the 3D view in `DrawWorld3d`, the 2D view in `UniverseRenderer3d_DrawBodies` over its 2D ground. Guards: a 2D entity cannot be added or moved into a 3D world (`AddObjectToWorld`, `MoveObjectBetweenWorlds`), and 3D worlds neither nest nor host (`PlanReparent`; the loader refuses a nested 3D world). **Identity:** every body made through `World3d_SpawnBody` (or loaded) has an entity id (`Body3d.id`) from the shared registry, recorded as a 3D body location (`EntityRegistry_SetBody3dLocation`: world and body index; `World3d_BodyOfId` resolves it), so components attach to it like any entity's; `EntityRegistry_GetEntity` returns NULL for it (it is not a `Newtonoid2d`), so every 2D path skips it. `World3d_RemoveBody` moves the last body into the gap (and updates its location), releases the id with its components, and starts the next step cold (warm starts and touches name indices). A world's destruction releases its bodies' ids. **Commands:** `CMD_CREATE_BODY3D` (`EnqueueCreateBody3d`: world id and `Body3dParams`, made by `Body3d_Make` at the drain), `CMD_MOVE_BODY3D` (`EnqueueMoveBody3d`: position, orientation and motion; wakes the body), and `CMD_DELETE_ENTITY` deletes a body too. **Damage** (`DamageSystem_UpdateWorld3d`, after `World3d_Update`): the 2D rules' id-level parts are shared (`DamageRules_OwnerAllows`, `DamageRules_ApplyToHealth`); a body with a ProjectileComponent is a dealer: a touch it begins with another body hurts that body by its DamageComponent amount unless it is its owner (a defeated body is removed) and consumes the dealer; touching a wall or block consumes it; the floor does not (it is where a lobbed shot lands). **Saving** (`scene_body3d_codec.c`): a 3D world is written with `"engine": "3d"` and a `"bodies"` array after its entities (shape, half extents, hull, position, exact orientation, velocities, mass, materials, sensor, sleep state, colours and the component codec's `"components"`); bodies take saved ids after their world's entities (`SceneIO_AssignSids`), so references to them (a projectile's owner) remap as an entity's; the loader validates them in phase A, allocates their ids in phase D, builds them (components first) in phase E, and releases unbuilt ones on failure. **Editing.** The World Manager's NEW view has ENGINE chips (2D / 3D) setting `Universe.next_kind`; `Universe_CreateWorld` makes a 3D world with `World3d_AttachToWorld` (no camera marker or starter objects, which are 2D entities). Picking: `Target_ResolveAtPoint` first casts the camera's screen ray (`Camera_ScreenRay`) into every visible 3D world (`World3d_PickBody`: the ray in each world's local space by `World3d_RayToLocal`, the inverse of `World3d_LocalToRootMatrix`, the placement shared with the drawing; `World3d_RayCast`: sphere quadratic, prism slabs), so a body is selected (an ENTITY ref with its id) in either view; the selection code keeps body ids alive (`World3d_BodyOfId`) and a body's world is its context world. A selected body is outlined in the selection colour (edges, or a sphere's three great circles). Dragging a selected body (`BodyDrag` in universe_system.c) slides it on the level plane through the grabbed point (`CMD_MOVE_BODY3D` each frame, held still); DELETE and the DELETE button remove it. The Entity Manager shows a **3D Body** card (`body3d_fields.c`, `sm.body.*` bindings) in place of the 2D Physics and Transform cards: shape, size (full size; a sphere's diameter, a hull's footprint scaled), position, velocity, spin (`type="vector3"`, `BIND_VECTOR3D`), mass, restitution, friction and state; edits rebuild the body (`Body3d_Make` on `Body3d_ParamsOf`) and wake it. The **spawn tool** over a 3D world spawns the active prefab as a body where the pointer meets the floor (`CMD_SPAWN_BODY3D`, `EntityFactory_SpawnBody3d`: the prefab made by the 2D factory, its id and components kept, its footprint (at most 16 corners) and extrusion height as a hull, or a box or sphere by the prefab's `"shape3d"`; its rotation, mass, materials, colours and SENSOR carried over). **Ctrl+Alt+3** (development aid) makes a 12 x 12 3D demo world with a block wall, a stack, a tumbling plank, thrown spheres, a stack of three discs and a tumbling hexagonal prism. The demo's bodies are queued through `CMD_CREATE_BODY3D`. Not yet: rotating bodies with the mouse or a field, multi-body bulk edit, portals and moves across kinds, shadows of bodies, rolling resistance.

**Draw order.** `DrawUniverseWorlds` draws in two passes: every visible nested world's ground (`DrawWorldGround`: grid and cells), then the root world's entities and each nested world's entities (`DrawWorldEntities`), so a flat world never covers a solid standing in front of it. Entities of different worlds are not depth-sorted against each other. A styled world is selected once per pass.

**Layers.** `PostFX_BeginScene` opens a layer at the global style. The universe renderer (`DrawUniverseWorlds` in `universe_renderer.c`) calls `PostFX_SelectWorldStyle` before each world's ground and entities: when the effective style differs from the open layer's, that layer is presented to the screen and a new one starts at the new style's pixel size, and after the last world the global style is selected again so the camera marker and debug overlays use it. The editor overlays (selection highlights, drop ghost, marquee) draw after `PostFX_EndScene` (`DrawUniverseOverlays`), so they stay sharp in any style. The whole world layer, overlays included, is clipped to the game viewport (`Gfx_BeginClip`); inside a low-res layer `gfx2d` widens every line to at least one retro pixel (`Gfx_SetMinLineWidth`). Worlds draw in depth-first order, so each layer covers the ones before it, in order. A layer that is OFF draws straight to the screen. The backend keeps up to four render targets, one per size, so switching layers allocates nothing per frame. Cost: one clear and one full-region present per layer. Limits: a styled world's layer covers earlier layers inside the whole viewport rectangle (transparent where nothing is drawn, so only drawn pixels show), and the pixel grids of different layers are not aligned to each other.

Scene file: a world with its own style writes `"style": "16bit"` (inherit is left out); an unknown name warns and inherits.

### Graphics settings

`system/graphics_settings.h` holds the player's graphics options in one `GraphicsSettings` struct, saved to `settings.json` beside the executable (a flat JSON object: `msaa`, `vsync`, `fps_cap`, `render_style` ("off" / "16bit" / "8bit", the per-world style names), `render_scale` (0.25 to 2, 1 = native) and `min_line_width` (1 to 4 px); a missing file or key keeps the default: MSAA on, VSync off, 60 FPS, OFF, 1, 1). `main` calls `GraphicsSettings_Load` and `GraphicsSettings_ApplyWindowFlags` before `InitWindow` and `GraphicsSettings_ApplyLive` after it. MSAA (4x, `FLAG_MSAA_4X_HINT`) is fixed when the window is created, so changing it is **restart-only** (`GraphicsSettings_RestartPending` reports a pending change); VSync, the FPS cap (0 = unlimited), the render style, the render scale and Min line apply at once (`GraphicsSettings_ApplyLive` runs after `PostFX_Init`). The render style is saved by `GraphicsSettings_SetRenderStyle`, which the STYLE chips and the ` hotkey (`PostFX_NextStyle`) call; edited Pixel / Levels / Dither values are not saved. **Render scale** supersamples layers that have no retro style: `OpenLayer` in `post_process.c` draws such a layer into a target `render_scale` times the region (window pixels per texel below 1, no line floor, since the transform widens lines by the same factor) and `PostFXBackend_Present` shrinks it back with bilinear filtering and no shader. Retro layers are unchanged. Only 2X is offered: the target is not multisampled, so it replaces MSAA for those worlds (about the same edge quality, plus smoothed texture edges), and at 1.5x lines resample unevenly and look patchy (a 1 px line is 1 or 2 texels depending on its position, sampled at a varying offset). **Min line** is the floor `EntityLineWidthOnScreen` applies to zoomed-out outlines. Each setter saves the file when its value changes. MSAA smooths what is drawn straight to the window (an OFF-style world, the UI); a 16-bit / 8-bit layer is drawn into a render target, which is not multisampled.

**Window mode** (`window`: "1800x900", the default, "1920x1080" or "fullscreen"; restart-only): `GraphicsSettings_ApplyWindowFlags` adds `FLAG_WINDOW_UNDECORATED` for fullscreen and `GraphicsSettings_WindowCreateSize` gives the InitWindow size (0 x 0 for fullscreen, which raylib reads as the monitor's size, so it is a borderless window covering the monitor with no video mode change). `main` reads the real size back into `screenWidth` / `screenHeight` (no longer constants) before the viewport layout is built, and the layout and auto UI scale follow from that size.

The options are edited in the Visual panel's **GRAPHICS** tab (`visual_panel.xml`, wired in `visual_panel_system.c`): Window chips (1800X900 / 1920X1080 / FULL, `gfx.window.*`, marked `*`), MSAA and VSYNC chips (ACTIVE when on), an FPS cap field (`gfx.fps_cap`, `fps` unit, 0 = unlimited), a Resolution field (`gfx.render_scale`, x unit, 0.25 to 2, applied on ENTER; below 1 renders fewer, blockier pixels), a Min line field (`gfx.min_line`, px) and a note. A restart-only option is marked `*` after its name, and the note "* applies after restart" takes the DANGER role while such a change is pending (`GraphicsSettings_RestartPending`); it returns to its own colours if the change is undone.

### Light component (the sun and point lights)

A `LightComponent` (`entities/light.h`, `ENTITY_COMPONENT_LIGHT`) makes an entity a directional light that shades the walls of extruded buildings: `heading` (direction TOWARD the sun in world space, radians counter-clockwise from +x; the COMP field is in degrees), `strength` (extra brightness 0 to 1 for a wall facing the sun) and `ambient` (brightness 0 to 1 for a wall facing away). A wall's brightness is `ambient + strength * max(0, n . toward_sun)`, applied to the entity's fill colour; the roof stays the plain fill colour.

**Which light applies.** `Lighting_ResolveForWorld` (`world/lighting.h`) returns the light in the world itself, else in the nearest ancestor world, else in the root world, else NONE (`SceneLight_Unlit`: ambient 1 and strength 0, so every wall keeps the plain fill colour like the roof and the scene shows no lighting effects). Dead or awaiting-deletion lights are ignored, so deleting the sun leaves the scene unlit. It runs once per world per draw and hands the renderer a `SceneLight`; the renderer never reads components.

**The default sun.** `InitUniverseSystem` spawns the `sun_0` prefab into the root world (`SpawnDefaultSun`), so a new scene starts with an editable light. A scene loaded from a file brings its own lights (the codec saves `light` like any component) and never spawns one; a scene with none is unlit. `sun_0` has no roles, no collision mask and the `static` and `no_contact_response` constraints, so it takes no part in physics. A light entity draws an arrow toward its sun so the heading can be read in the editor.

Prefab: `{ "components": { "light": { "heading_degrees": -123.7, "strength": 0.45, "ambient": 0.55 } } }` (every key optional, strength and ambient 0 to 1). COMP view: a LIGHT section with Heading, Strength and Ambient fields.

**Point lights and darkness.** A light has a `type`: SUN (above) or POINT, with `colour`, `radius` (world units of its world, up to `LIGHT_RADIUS_MAX`) and `intensity` (0 to `LIGHT_INTENSITY_MAX`). Every field is saved whatever the type, so switching type keeps the values; older scenes and prefabs load as SUN. **Height:** a point light also has an `anchor` (BASE / MIDDLE / TOP: 0, half or all of its entity's extrusion height; 0 without an extrusion) and a `height_offset` (world units, up to `LIGHT_HEIGHT_OFFSET_MAX` either way), saved as `"anchor"` and `"height"` (absent: BASE, 0, a light on the ground as before). `Lighting_PointLightHeight` is the one rule: entity z + anchor + offset, never below the ground, so a projectile's light rides its arc and a TOP light follows a lamp post's height. It sets `ScenePointLight.height` (the shader's `uLights[i].w`, so walls are lit from the light's real position), the ground pool (`DrawPointLight`: reach falls with the 3D distance, so a raised light's pool is sqrt(r^2 - h^2) across and dimmer, and none once h >= r), the shadows and the editor mark (the reach circle where the light meets the ground, plus a line up to the light). An entity is not lit by its own light (`SceneLight_WithoutPointLight` in `DrawEntityBody`; `ScenePointLight.entity_id`). COMP LIGHT: BASE / MIDDLE / TOP chips and a Height field. Prefab: `"light": { ..., "anchor": "top", "height": 0.2 }`. **The visible source:** a light component is invisible, as in standard engines; it only lights things. A visible bulb is an emissive body (LOOK Emissive, see the Material component section): `lamp_0` is a small emissive disc carrying a point light, and a bulb hanging above a post is a small raised emissive entity. (The light's own `glow` core was removed; an older file's `"glow"` key is ignored.) **Bloom** (`system/bloom.h`, `bloom_raylib.c`, `resources/shaders/bloom.fs`): after the light map and before the editor overlays, `Bloom_Apply` copies the lit viewport from the screen into an image (`rlBlitFramebuffer`, which also resolves MSAA; same size, as a resolve cannot scale), keeps its near-white parts at a quarter of the size (bright pass: luminance above the effects' `bloom_threshold`, 0.9 by default, easing in, so the parchment cell fill at about 0.87 does not glow), blurs them across and down, Bloom size times (a 9-tap Gaussian in 5 filtered taps; a blur of a blur is wider, so the blur width is about 1.73 x `BLUR_SPREAD` (2) x sqrt(passes) x the downsample (4) screen pixels: about 20 px at the default 2, and the glow reaches 2 to 3 times that past a bright edge, in screen pixels whatever the zoom), and adds the result back over the viewport at the strength. It works on the image on screen, so whatever covers a bright thing hides its glow. EFFECTS tab Glow card: Strength (0 to 1, 0 = off), Thresh and Size (blur passes, 1 to 6); the BLOOM preset is strength 0.6. The light map, bloom and the custom filter share `render_image_raylib.h` (internal: make, draw and release their render textures, `RenderImage_CopyScreen` for the viewport copy, and `RenderImage_ShaderLoaded`: a shader that fails to compile comes back as raylib's default shader, which `IsShaderValid` still accepts). **Custom filter** (`system/custom_filter.h`, `custom_filter_raylib.c`, `resources/shaders/custom.fs`): a fragment shader of your own run over the lit viewport, after the light map and before bloom (what it brightens still blooms). It is compiled on first use. **Recompiling shaders** (`system/shaders.h`): the GRAPHICS tab's RECOMPILE SHADERS button, or F5, recompiles every shader from its file (`Shaders_RecompileAll`: post_process, lit_solid, bloom, custom). Each module reloads its own (`PostFX_ReloadShader`, `Gfx_ReloadLitSolids`, which also rebuilds its vertex array as the attribute locations come from the shader, `Bloom_ReloadShader`, `CustomFilter_ReloadShader`): a version that compiles replaces the running one, one that does not is discarded (`RenderImage_DiscardShader`, which also frees the location table raylib leaves behind) and the running one keeps going, with the GLSL error and its line number in the log. Debug builds read the shaders from the source tree (`RESOURCE_SOURCE_DIR`, set in CMakeLists.txt; `SHADER_PATH`), so an edit saved there shows on the next recompile without a rebuild; other builds read the copy beside the executable. The basis editor moved to Shift+F5. The shader gets `texture0` (the lit world, `fragTexCoord` 0 .. 1 with y running up), `uTexSize`, `uTime` and `uParams` (P1 .. P4). EFFECTS tab Custom card: OFF / ON chips and P1 .. P4 fields (`custom`, `custom_p1` .. `custom_p4`; off, all 1 by default). The template passes the image through and has commented examples (grayscale, posterise, wobble, Sobel edge lines). Limits: like the light map it is applied after the retro styles and screen effects; without the shader (web build) there is no bloom. Only a SUN is a world's sun (`Lighting_FindLightEntity` skips points). **Walls are lit per pixel.** `DrawExtrudedProfile` draws a solid's walls and outline edges through the lit-solid shader (`Gfx_BeginLitSolid` / `Gfx_DrawLitTriangle` / `Gfx_BeginLitOutline` / `Gfx_DrawLitLine` / `Gfx_EndLitSolid` in `gfx2d.h`; `resources/shaders/lit_solid.vs` / `.fs`). raylib's batch has no spare vertex slot (its normal is normalised as it is set), so `gfx2d_raylib.c` keeps its own vertex buffer (rlgl's low-level VAO calls) whose vertices carry the window pixel, the projective w (the vertex shader scales the clip position by it, so the GPU interpolates perspective-correctly) and the world position (x, y, height); pending batched drawing is flushed first, so draw order holds. Each vertex also carries its surface's outward normal: a wall's face normal (`ProfileFaceNormal`), or for an outline edge the average of the faces either side (`ProfileEdgeNormal`). The fragment shader lights each pixel: the sun's shade (`ProfileFaceShade`'s rule, cel bands included) times the world's ambient light (`SceneLight.ambient_red/green/blue`, from the world's AMBIENCE or the nearest ancestor's; 1 with none), plus each point light in the world itself (`SceneLight.points`, up to `SCENE_MAX_POINT_LIGHTS` = 8, the shader's array size; listed by `Lighting_ResolveForWorld` with `Lighting_IsLivePointLight`, the one test shared with the light map): amount = reach (1 at the light to 0 at its radius, by 3D distance to the light on the ground) x facing (the normal against the direction to the light); a wall facing a light brightens by 0.6 x amount x its colour, one facing away darkens by 0.3 x amount x its mean brightness. Outline edges are rim-lit: the outline colour plus 0.8 x amount x the light's colour, facing judged by the edge's normal. The same rim light outlines flat entities and solids' roofs: every polygon outline goes through `DrawPolygonOutline` (draw_primitives.h), which draws its edges as lit lines (each edge's normal at right angles to it, away from the centroid, at the polygon's height) when a point light of the world reaches it, and plain joined lines otherwise (no light, a corner behind the camera, or no shader). With cel shading each amount snaps to steps of 1 / bands. A straight wall is two triangles; a textured taper is cut into a 4 x 4 grid to keep its bilinear texture layout. If the shader cannot load (or on the web build) walls are flat-shaded by the sun and the darkness only (`ProfileFaceShade`, `ProfileFaceNormal`). Each drawn wall face is also recorded as a mask (`LightMap_AddMask`, cleared by `LightMap_ClearMasks` at the start of `UniverseRenderer_Draw`), and `LightMap_End` writes the masks into the map as "unchanged", so the ground's pool behind a wall never shows on it. Roofs, sprites and flat entities still take the light map. **Shadows:** a point light with a solid (an entity drawn with an extrusion) in reach is drawn on its own (`LightMap_BeginShadowedLight` / `LightMap_EndShadowedLight`): its disc and then its shadows in black replace what is under them in a scratch image cleared to black, which is then added to the map, so a shadow removes only that light. A point of a solid at height H lands h / (h - H) times as far from under a light at height h (`ShadowLanding`), so a solid lower than the light casts a shadow that ends: `Lighting_ForEachShadowRegion` (world/lighting.h, shared with the 3D view) hands out the landed base (triangulated) and, per footprint edge, the band between where it lands from the base and from the top (a trapezoid). A solid as tall as the light or taller (or whose top lands beyond twice the radius) shadows out to an arc at twice the radius instead. A solid whose base is above the light casts none, and nor does one round the light that rises above it (`ShadowCasterOf`, lighting.c). The 2D view fills each region black (`FillShadowRegion`). Cost: one clear and one full-region draw per shadowed light. Limits: lights in another world (a parent's lamp) do not shade or shadow these walls; the wall term is not shadowed (a wall behind another solid is still lit by the lamp). Point lights lift a dark world and also brighten and tint a fully lit one, up to 2x: the light map is stored at half scale (`LIGHT_MAP_SCALE`, `LightMap_Encode`; 128 = unchanged) and applied with a doubled multiply (`rlSetBlendFactors(RL_DST_COLOR, RL_SRC_COLOR, RL_FUNC_ADD)`, i.e. 2 x light x pixel), and the pass runs while any drawn world is dark or any point light is drawn. **World components:** a world's id carries the WORLD tag, so a world can hold components; `EntityComponent_AppliesTo` (entity_components.h) says what applies to entities, worlds or both, and `EntityRegistry_AttachComponent` refuses the rest. AMBIENCE (`entities/ambience.h`: `darkness` 0 to 1 and the ambient `colour`) applies to worlds only; LIGHT applies to both, and on a world it is that world's global light, a SUN whatever its type (`Lighting_FindLightEntity` takes a light carried by the world itself). World records save their components under `"components"` with the same codec as entities (`SceneComponentCodec_Write` on the world's id; validated, then attached after the world exists; the root's previous components are removed first, as the root keeps its id across loads); an older file's root `"darkness"` loads as an AMBIENCE on the root. When any drawn world is dark or a point light is drawn, after `PostFX_EndScene` and before the editor overlays `UniverseRenderer_DrawLighting` fills the light map (`system/light_map.h`, a viewport-sized render texture in `light_map_raylib.c`): cleared to the root world's ambient light (`AmbienceComponent_AmbientLight`: colour x (1 - darkness); fully lit with none), then each nested world with its own AMBIENCE lays its ambient light over its grid area in draw order (replacing what is below, so a world without one shows its parent's), then `LightMap_BeginLights` switches to adding and each live point light of each drawn world is added as a soft disc projected through its world's matrix (flat on the ground, an ellipse under a tilted camera; `Gfx_DrawTriangleColours` triangles from the light's colour x intensity at the centre to nothing at the rim), and the viewport is multiplied by twice it. Limits: no shadows; the light map is applied after the retro styles and screen effects, so it is neither pixelated nor curved. A point light draws a circle of its radius in its colour in the editor. COMP view: SUN / POINT chips and Colour, Radius and Intensity fields. Prefab: `"light": { "type": "point", "colour": "#FFC870", "radius": 6, "intensity": 1 }` (`lamp_0`).

**Shared component cards.** `system/ui/component_cards.h` binds the LIGHT and AMBIENCE card fields for any panel, so the Entity Manager and the World Manager share one implementation. A panel registers a target getter with `ComponentCards_AddTarget` (returns an owner index; the same getter returns the same owner) and calls `ComponentCards_BindLight` / `ComponentCards_BindAmbience` with its id prefix (`sm_light_`, `wm_light_`, `wm_ambience_`); the binding key is owner x 16 + field. `ComponentCards_BuildDefault` builds the component an ADD attaches. **World Manager COMP tab** (after PROPS): a LOOK card (the world's grid Fill and Line colours, `wm.look.fill` / `wm.look.line`; for the root world, which is not drawn as a grid, they are relabelled Background and Grid and replace the palette's viewport background and universe grid line in `UniverseRenderer_Draw`. A root colour with alpha 0, the default, follows the UI palette and reads "auto"; typing `auto` resets it) and, for the primary shown world, Attached cards and Available ADD rows for LIGHT and AMBIENCE (`WorldManager_RefreshComponents` picks which each draw). ADD and REMOVE go through the command queue (`EnqueueAttachComponent` / `EnqueueRemoveComponent`) like the Entity Manager's.

### Projectile templates (data-driven)

A projectile template is one JSON file in `src/engine/projectiles/` (a separate folder from `prefabs/`, so templates never appear in the spawn-tool prefab list). CMake copies the folder beside the exe next to `prefabs/` (a POST_BUILD step, like the prefabs). It runs when the exe is relinked, so after editing only a JSON file, build once with a source change or copy the folder by hand. A new file needs no re-configure.

**Load order and fallback.** `Projectile_InitTemplates()` runs once in `InitGameplayScreen`, BEFORE `InitEntityCatalogue()`, so prefab `"projectile"` names resolve while the prefabs are parsed. `Projectile_DisposeTemplates()` runs at shutdown. The table is a fixed array of `PROJECTILE_TEMPLATE_MAX` (32) `ProjectileDefinition`s, so there is no per-fire allocation and nothing to free. The compiled-in bolt is always present: if the folder is missing or broken, only the built-in bolt exists and firing still works. A valid `bolt.json` overrides the built-in bolt's values in place.

**Indices.** The bolt is index 0 (`PROJECTILE_TEMPLATE_BOLT`). Every other template follows, sorted by name (`strcmp`), so an id is stable within a run and the same across runs for the same files. It can change when files are added or removed, so save data must store the name, not the id. `ProjectileType` is a typedef'd `int` id. `Projectile_TemplateCount()` is the runtime count (replaces the old enum count), `Projectile_GetDefinition(id)` is a bounds-checked O(1) array lookup (NULL when out of range), `Projectile_TemplateName(id)` returns the name and `Projectile_TypeFromName(name, &id)` resolves a name. The Launcher Template field clamps to `[0, Projectile_TemplateCount() - 1]`, and `LauncherComponent_IsValid` uses the same count. A launcher's muzzle speed uses the selected template's mass (`Projectile_LaunchSpeed`, unchanged).

**Schema** (`schema_version` 1; keys are snake_case, enums are lower-case strings):

| Key | Meaning |
| --- | --- |
| `name` | Required. Unique, lower case letters, digits and `_`, under 32 characters |
| `shape` | Required. `{"type": "triangle_equilateral", "radius": > 0}` or an authored polygon `{"type": "polygon", "vertices": [[x, y], ...]}` (see "Polygon hit-boxes") |
| `mass` | Required, `> 0` |
| `damage` | Required. `{"amount": > 0, "type": "physical"}` (a zero amount is rejected because `DamageComponent_Initialise` rejects it; `type` is optional) |
| `pierce` | Required whole number `>= 0`. **Piercing is not implemented** (no `pierce_remaining` decrement, no `recent_hits`), so a value above 0 logs a warning and has no effect. Do not ship a piercing template yet |
| `lifetime_seconds` | Required, `> 0` |
| `collides_with` | Required array of role names (`wall`, `newtonoid`, `projectile`, `effect`, `camera`) |
| `capabilities` | Optional array: `damageable`, `velocity_aligned`, `affect_owner`, `sensor` (`velocity_aligned` is always added at spawn) |
| `constraints` | Optional array: `pinned` (alias `position_locked`), `static`, `no_contact_response` |
| `visible`, `selectable` | Optional booleans, both default `true`. `false` clears that status flag on every spawned projectile (for example an unselectable bolt) |
| `line_colour`, `fill_colour` | Optional. A palette name (`ink`, `parchment`, `olive`, `terracotta`, `teal`, `axis_x`, `axis_y`, `light_grey`, `grey`) or an `[r, g, b, a]` array of 0 to 255, as the sprite tint does. Defaults: ink line, terracotta fill |
| `sprite` | Optional. Same keys and parser as the prefab `sprite` block (`ParsePrefabSprite`): `texture_path` (required), `size` (world units), `offset`, `tint`. Unlike a prefab, `size` may be omitted and then defaults to the visual diameter, `2 * shape.radius` on both axes, so the texture matches the collider |

```json
{ "schema_version": 1, "name": "slug",
  "shape": { "type": "triangle_equilateral", "radius": 0.18 },
  "mass": 0.04, "damage": { "amount": 2.0, "type": "physical" },
  "pierce": 0, "lifetime_seconds": 2.0, "collides_with": ["wall", "newtonoid"],
  "line_colour": "ink", "fill_colour": "teal" }
```

**Invalid data.** A required field that is missing or invalid (or a wrong `schema_version`, an unreadable file or bad JSON) logs a warning and SKIPS that template; the rest still load. An optional field that is invalid (an unknown colour, flag name or damage type) logs a warning and uses the built-in default for that field. An unknown key logs a warning and is ignored. A duplicate name, or a full table, skips the later template with a warning. An unknown prefab `"projectile"` name warns and uses the bolt.

**Sprites.** `texture_path` is resolved ONCE inside `Projectile_InitTemplates` (`TextureRegistry_LoadOrGet`, through `SpriteComponent_Initialise`) and the `TextureId`, size, offset and tint are stored in `ProjectileDefinition.sprite` with a `has_sprite` flag. `InitGameplayScreen` calls the idempotent `TextureRegistry_Init()` just before `Projectile_InitTemplates()` (the window already exists). `SpawnProjectile` only copies that handle into a `SpriteComponent` with `EntityRegistry_AttachSprite` (an attach failure unwinds the entity like the damage and projectile attaches), so firing does no file, texture or string work. The texture registry stays the sole owner: templates hold a handle and never call `UnloadTexture`. The sprite is visual only: the collider, mass and hits come from `shape`. If the block is invalid or the texture cannot be loaded, a warning is logged and `has_sprite` is false, so the projectile draws its coloured triangle (never invisible). The renderer rotates a sprite with the entity's rotation, and projectiles are velocity aligned, so author projectile textures pointing along +x (basis u): the texture's forward then matches the flight direction. The path is relative to the working directory like prefab textures (`resources/` is copied beside the exe by CMake). The COMP view has no SPRITE card, so a textured projectile shows the same cards as before (no new UI was added).
### Polygon hit-boxes (authored vertices)

One schema and one parser (`ParsePrefabPolygon` in `entity_prefab_loader.c`, declared in `prefab_json.h`) serve both prefabs and projectile templates:

```json
"shape": { "type": "polygon", "vertices": [[0.25, 0.0], [0.0, 0.06], [-0.25, 0.03], [-0.25, -0.03], [0.0, -0.06]] }
```

- **Where.** Projectile template: the top-level `"shape"` (beside `triangle_equilateral`; `radius` is not used). Prefab: an optional `"shape"` object INSIDE `components.physics`. When it is present, `width` and `height` are optional and ignored (they are set from the vertex bounds, which the detail strip shows). When it is absent the prefab is read exactly as before, so every existing prefab is unchanged. Only the plain `standard` entity path honours it: a polygon prefab that also has a `portal`, `rotor` or `gear` block is rejected with a warning (those build their own geometry).
- **Local space.** Vertices are world units relative to the entity anchor and unrotated. `+x` is basis u (the entity's forward, the same direction as a sprite texture's forward), `+y` is basis v. The entity's transform and rotation place them in the world, so nothing is baked in world space. Examples: `src/engine/projectiles/dart.json`, `src/engine/prefabs/hex_wedge_0.json`.
- **Clean-up at load** (`Polygon_BuildHitbox` in `math/geometry.c`). The points are checked for finite values, then replaced by their convex hull (Andrew's monotone chain), which also winds them counter-clockwise (the engine's box and primitive convention) and removes duplicate and collinear points. SAT collision needs convex shapes, so a CONCAVE (or self-crossing) input logs a warning and is replaced by its convex hull. Between 3 and `MAX_SHAPE_VERTICES` (64) points are accepted as input, so the result has 3 to 64.
- **Re-centring.** The vertices are then shifted so the polygon's AREA centroid is the anchor. The anchor is therefore the centre of mass, so the body rotates about its centre and the moment of inertia (computed from the vertices by `CalcMomentOfInertia`, exact for a uniform-density convex polygon about the origin) is correct. A `sprite` offset is shifted by the same amount (`offset - centroid_shift`, prefab and template alike) so the art stays aligned with the shape. A sprite at offset `[0, 0]` on an off-centre polygon therefore moves with the shape, and an authored offset is relative to the AUTHORED origin.
- **Derived values.** The spatial-map bounds and `Projectile_DefaultMuzzleDistance` come from the vertices through the normal bounds update. A template sprite with no `size` defaults to the vertex bounds (`PolygonShape_Size`) instead of `2 * radius`. Mass is authored (not derived from the area).
- **Invalid data.** Fewer than 3 or more than 64 points, a vertex that is not a finite `[x, y]` pair, fewer than 3 distinct points after clean-up or zero area (all collinear) log a warning and the shape is rejected. A template is then SKIPPED and a prefab is REJECTED (its file does not load), matching each loader's rule for other invalid required data; neither falls back to a default shape. A concave shape is not an error (hull plus a warning).
- **Storage.** The cleaned polygon is a fixed inline `PolygonShape` (`count`, `vertices[64]`, `centroid_shift`) in `Newtonoid2dParams.hitbox` (so `EntityCreateParams` stays copyable by value, with no heap) and `ProjectileDefinition.hitbox` (about 520 bytes per template). `SpawnProjectile` and `StandardEntity_Create` copy it into the entity's own `surface_vectors` array with `CreateSurface_FromPolygon`; the entity owns that array like any other shape. Firing does no JSON or hull work.
- **Hull helper.** `ConvexHull_2d` (`math/geometry.c`) is the single monotone-chain implementation; the SAT rotor hull (`world_physics.c`) and the hull gizmo (`world_renderer.c`) call it instead of private copies.
- **Editor note.** The geometry editor can still drag a vertex of a polygon into a concave shape (and re-centres to the bounds centre, not the centroid); SAT assumes convexity, so such an edit is unsupported.
**Spawned projectiles** store `template_id` in `ProjectileComponent`, shown read-only as "Template" (its name) on the COMP PROJECTILE card. The COMP LAUNCHER card keeps the editable integer "Template" and adds a read-only "Template name".

**Behaviour still needs code.** Data only describes stats, shape, colours and flags. Explosive, homing and piercing projectiles are future components (not implemented); a template cannot invent them. A hot-reload hotkey that re-reads the folder is a possible later addition (NOT implemented); it would have to keep ids stable for projectiles already in flight.

The JSON helpers (`ReadPrefabFloat`, `ReadPrefabFloatMember`, `ReadEntityRoles`, `CopyLowercase`, `ParsePrefabSprite`) are shared with the prefab loader through `entities/prefab_json.h`.

## State and Ownership

The UI and world systems use global state, including `G_UIState`, the universe, panel instances, and shared frame counters. Selection should go through the central UI selection setters so the selected entity ID, pointer, cell, and callback remain consistent.

There is no separate "current world" state. The context world is derived on every call from the `SelectionSet` primary by `UIState_GetContextWorldId()` / `UIState_GetContextWorld()` (`ui_system.c`): a world primary is that world, an entity or cell primary resolves to its owning world, and an empty set or stale primary resolves to the root world (the root world's id, never `INVALID_ENTITY_ID`). The World Manager (right panel), debug spawn, world pause hotkey, geometry editor and world-flag fallback all read it. Creating a world (`CreateNewWorld(true)`) replaces the selection with the new world, so it becomes the context world. Selection (`TargetRef.as.world_id`, `as.cell.world_id`), command payloads and drag state hold world `EntityId`s, never array indices (delete compacts `Universe.worlds[]`); every consumer re-resolves them through `Universe_GetWorldById`, and a deleted world's id resolves to `NULL`. World labels in the UI use the id's registry slot (`WORLD #<slot>`, as in the TREE view); the root reads `ROOT`.

The project uses manual memory management. UI elements are allocated from a pool when possible, while collections may own separate internal buffers. Read [OWNERSHIP.md](../OWNERSHIP.md) before changing allocation or collection lifetimes, especially for embedded collections and shallow disposal functions.

New allocation and copy operations in module code should use the wrappers in `memory/cmemory.h` where an equivalent wrapper exists.

## World Growth

Painting a cell with the cell-paint tool just outside a nested world's grid grows that world's dense row-major `Cell[]` (all four directions, capped at `MAX_WORLD_GRID_DIMENSION` = 512 per axis). Negative growth shifts the integer `Space2d.grid_origin` so cells and entities keep their local coordinates. Cells, commands, `TargetRef` and selection are identified by ABSOLUTE lattice coordinates (world + `lattice_x`/`lattice_y`), which survive growth; the dense index is resolved at the point of use. Growth happens ONLY in the command drain (`Universe_GrowWorldToInclude`); never call it elsewhere because it reallocates the cell buffer. Pure helpers live in `include/world/world_growth.h`.

## Nested Worlds

A world can be hosted inside another world (fixed nesting: a hosted world is NOT a physics body in its parent; it keeps its own grid, entities, gravity and container walls in its own local frame, like a root-level world). The hierarchy API lives in `universe.h`.

- **Hierarchy.** The only parent link is the world body's `parent_id` (`world.c`, `CreateWorld`): the root id for a root-level world, the hosting world's id for a hosted one, `INVALID_ENTITY_ID` for the root. `Universe_GetWorldParentId`, `Universe_GetDepth` (root 0, cap `UNIVERSE_MAX_WORLD_DEPTH` = 4, total still capped by `UNIVERSE_MAX_WORLDS`), `Universe_GetChildIds` and `Universe_GetDrawOrder` read it. Creation beyond either cap is refused with a warning.
- **Composed tunnel.** `world->tunnel.source_to_dest_mtx` is the LOCAL-TO-ROOT matrix: the parent's local-to-root composed with the world's own local-to-parent (`BindWorldTunnel`). `ResolveWorldToPixelMatrix`, `ResolvePixelToWorldMatrix` and `ResolvePixelToWorldFrame` are unchanged, so picking, drag, the geometry editor and rendering work at any depth. Every path that edits a frame or reorders `worlds[]` (create, drag, basis edit, grow, trim, delete and compaction) calls `Universe_RebindSubtree`, which rebinds a world and its descendants parents first by walking the tree (never array order). `uni_coords_center` mirrors `frame.origin_in_parent` and is therefore PARENT-local; `world->bounds` is the ROOT-space AABB of the composed grid rectangle.
- **One extent.** A world's extent is its grid rectangle `[grid_origin, grid_origin + (columns, rows))`; `NewSpace2d` sets `frame.local_min/max` to it.
- **Picking.** `Universe_FindWorldAt` returns the DEEPEST world under a root-space point. Each world is tested in its own local space with the true inverse of its composed matrix (`Universe_WorldContainsRootPoint`), so shears and rotations are exact at every level. A point over an absent cell of a child still resolves to the child.
- **Draw order.** The universe renderer draws pre-order depth-first (a parent, then each hosted world and its subtree), so a child is never hidden behind its parent. No clipping is needed.
- **Footprint policy.** A world hosted in a non-root world must sit on whole cells of EVERY non-root ancestor: axis-aligned basis, cell size a whole number or 1/n, integer origin, and grid edges on whole ancestor cells (rules A1-A4, evaluated on the placement that excludes the ancestor's own frame), and its grid rectangle must lie inside the direct parent's grid over PRESENT cells, clear of siblings and of parent entities (F5-F8). `Universe_ValidateHostedPlacement` is the single validator; it first snaps the proposal (`1/3` typed as `0.3333` becomes exactly `1/3`). The covered parent cells are carved ABSENT (absent cells are solid walls, so parent entities cannot enter) and restored on delete. Root-level worlds are exempt. A hosted world never grows; the paint scan skips it. A refused creation, move or basis edit changes nothing and logs. Painting a parent cell under a footprint is refused (`CMD_ADD_CELL`), and trimming a parent keeps every child footprint.
- **Delete and promote.** Deleting a world restores its footprint (tile type 0) and promotes its children to its parent: each child's frame becomes `L2P(deleted) x L2P(child)`, so its root-space matrix is unchanged, and its footprint is re-carved in the new parent. The every-ancestor rule guarantees promotion is always valid. A batch containing both a parent and its child gives the same result in any order.
- **Pause cascade.** `Universe_IsWorldPaused`: a world is simulated only while it and every non-root ancestor are unpaused. New worlds start paused. Other flags do not cascade, and `WORLD_FLAG_VISIBLE` is still unread (nothing hides a world today).
- **Drag.** Walking from the deepest world under the pointer up through its ancestors, the first selected world decides the drag target (so a parent covered by a child can be dragged); a selected non-draggable world gives no drag. A root-level world follows the pointer live (`Universe_SetWorldOrigin`, root-level only); a hosted world is not changed during the drag and a ghost outline follows the pointer instead. Dragging a world moves its whole subtree because child frames are parent-local. The root is never draggable.
- **Drag to nest / un-nest.** On release inside the game viewport, `Universe_ResolveWorldDrop` picks the deepest world under the pointer with the dragged world's subtree excluded (the root when none) and plans the placement with `PlanReparent`: over a world it nests (or moves within the same host) at the closest valid whole-cell origin (Chebyshev rings up to `HOSTED_DROP_SEARCH_RADIUS` = 8 cells, nearest to the exact position within the first ring that has a valid cell); over empty space a hosted world un-nests with its on-screen placement unchanged. The depth cap counts the whole subtree, and a world can never be moved under its own descendant. The move is applied by `CMD_REPARENT_WORLD` -> `Universe_ReparentWorld`, which re-plans (authoritative), restores the old footprint (tile type 0), carves the new one and rebinds the subtree. With no valid position the drop is cancelled (a root-level world returns to its start). Releasing a root-level world over another world now nests it (or springs back). While dragging, the landing footprint is outlined in the `ACTIVE` role colour, or the host grid in the `DANGER` colour when nothing fits.
- **Marquee.** A marquee wholly inside a world's grid selects only the deepest such world (and the entities it touches there); otherwise every world whose bounds overlap is selected, as before.
- **Crossing worlds.** Entity drags and portals use `MoveObjectBetweenWorlds`; the drop target is the deepest world with a present cell under the pointer (a hole hands the drop to the parent, up to the root), and the entity's `parent_id` becomes that world's id.
- **UI.** NEW WORLD always creates a root-level world (nest it by dragging). The World Manager PROPS card shows `Origin` (in the parent's lattice units) and `Hosted` (`ROOT d<depth>` / `W#<slot> d<depth>`), the info strip prints `Child d<depth> #<slot>:` over a hosted world, and diagnostics label the child origin and local coordinates. The TREE view's six slots (entity, four worlds, root) fit the depth cap.
## Persistence (save/load)

The whole scene (camera, every world, cells and entities with their components) is written to one JSON file, `saves/quicksave.json`, and read back by the same module. Requests are queued and run at ONE point per frame, `SceneIO_Service`, called right after `ProcessCommandQueue` in `UpdateWorldSimulation`, so no world is mid-update while the scene is read or replaced.

**Start-up.** `main` calls `SceneIO_RequestLoadLatest` after the gameplay screen is set up: it queues a load (no confirmation) of the newest `saves/*.json` by modification time (`FS_FileModifiedTime`; `.bak` / `.tmp` files are not matched), which runs at the first frame's service point. With no save the default scene stays.

**Hotkeys and buttons.** Ctrl+S saves, Ctrl+O loads (both ignored while a UI element has focus). Loading asks first: Ctrl+O and the toolbar Load button call `SceneIO_PromptLoad`, which opens the confirmation dialog (below) and only its LOAD button queues the load. With no `saves/quicksave.json` it shows "No quick save found" and opens nothing. The toolbar file group (`tool_save`, `tool_load`) runs the `save-scene` / `load-scene` commands (`CMD_SAVE_SCENE` / `CMD_LOAD_SCENE`). Ctrl+Alt+R runs the round-trip self-check (below). The result of each action shows for about four seconds in the info strip (`infostrip.status`). Ctrl held disables W/A/S/D panning and the basis editor's O scaling so the shortcuts do not clash. On Web the requests only report "Not available on Web".

**Layout** (`include/persistence/`, `src/engine/persistence/`):

- `scene_io.c`: requests, the service point, saved-id assignment, the streaming writer (hand-written `fprintf`, `%.9g` floats so every float round-trips exactly), durable file replacement (write `<file>.tmp`, `FS_FlushToDisk`, then `FS_ReplaceFile`: `ReplaceFileA` or `MoveFileExA` with write-through on Windows, copy to `.bak` then `rename()` on POSIX; a failure leaves the previous save intact), the in-memory writer (`SceneIO_SaveToMemory`), the sleeper audit and the self-check.
- `scene_world_codec.c`, `scene_entity_codec.c`, `scene_component_codec.c`: one codec per level. Components use a table indexed by `EntityComponentType` with `_Static_assert`s on the table size and component sizes, so a new component cannot be forgotten silently.
- `scene_load.c`: the loader. `scene_migrations.c`: schema versions (`SCENE_SCHEMA_MIN`..`SCENE_SCHEMA_CURRENT`; a newer file is refused, unknown keys are ignored and listed in debug logs). Schema 2 adds `"engine": "2d" | "3d"` to every world (`world/world_kind.h`, the engine that simulates it, fixed at creation); the 1 -> 2 migration stamps `"2d"` on every world of an older file, and this build refuses a `"3d"` world until the 3D engine exists.

**Ids.** Saved ids ("sid") are dense: root world 1, nested worlds in `Universe.worlds[]` order, then each world's entities in `objects` order. Every cross reference (parent, portal destination, relation target, projectile owner, launcher target) is stored as a sid and remapped on load. Live ids are allocated fresh with `EntityRegistry_AllocateId`; the registry is never re-initialised.

**Load phases.** A parse, migrate and validate everything (a bad file changes nothing). B snapshot the live scene to memory. C clear transient input, selection and drag snapshots, then `Universe_Reset`. D create worlds and allocate ids. E build and register each entity. F link worlds, rebuild spatial maps, seed sleep records, restore the camera. A failure after C reloads the snapshot; if that also fails the universe is left as a fresh empty root.

**Sleeping entities stay asleep.** A sleeper is the SLEEPING flag plus zeroed motion, but the wake rules read `ContactPersist` records, not entity fields. The loader therefore (1) recomputes mass properties with `Newtonoid_RefreshMassProperties` (sleepers never get them recomputed, and the wake rules classify a sleeper from its inverse mass), (2) registers with `AddObjectToWorld_Restore` (no quiet wake), (3) attaches components before registering so no lifecycle hook runs, (4) calls `ApplySleep` last, and (5) re-creates the sleeping pairs from the file's `sleep_pairs` (with `ContactPersist_Touch`, which also fixes the pair order after the id remap) and replays `noted_gone`. Never call a waker from the load path (`WakeUp`, `AddObjectToWorld`, `MoveObjectBetweenWorlds`, `EntityFactory_*` and the others listed at the top of `scene_load.c`). After a load the sleeper count is logged again 120 frames later and the status line warns if sleepers woke.

**Self-check (Ctrl+Alt+R).** Saves to memory (A), loads A, saves again (B) and requires A and B to match byte for byte, every sleeping pair re-seeded and the same sleeper count. It logs and shows PASS or FAIL (with the first differing line). Entity ids change, but the scene is equivalent afterwards.

## Confirmation Dialog

`ConfirmDialog_Open` (`include/system/ui/confirm_dialog.h`, `src/engine/system/ui/confirm_dialog.c`, `src/engine/ui/components/confirm_dialog.xml`) is the shared modal "are you sure?" prompt. Style rules are in `UI_STYLE_GUIDE.md` ("Confirmation dialog").

**Contract.** One dialog at a time (opening while one is open returns `false`). Strings are copied, so temporaries are fine. The callback runs exactly once, after the dialog has closed, with `confirmed` true (confirm button or Enter) or false (cancel button, Esc or `ConfirmDialog_Cancel`). A click outside the sheet does nothing. The dialog survives a UI rebuild (resize, UI scale, palette).

**Input gate.** One central gate, in `UpdateInputSystem`: while `ConfirmDialog_IsOpen()` the route chain is skipped. `ConfirmDialog_Update` handles Enter, Esc and the two buttons, and `WorldSystem_TickSimulation` keeps the worlds running or paused as they were. `ResolveUIRootTarget` returns only the dialog's tree while it is open, and `UpdateGameplayScreen` skips the debug hotkeys and the backtick render-style key (read outside the chain). Esc is also raylib's window exit key, so `ConfirmDialog_Open` suspends it (`SetExitKey(KEY_NULL)`) and closing restores it.

**Calling it from another feature** (for example a future "delete world" confirmation):

```c
// Called when the user presses the button. The callback fires after the dialog closes.
static void OnDeleteWorldAnswer(bool confirmed, void *user_data)
{
    if (confirmed)
    {
        EnqueueDeleteWorlds((EntityId *)user_data, 1); // Queue the real work; do not run it inside the UI handler.
    }
}

static EntityId s_world_to_delete; // The dialog copies its strings but not user_data, so keep it alive (static or heap).

void RequestDeleteWorld(EntityId world_id)
{
    s_world_to_delete = world_id;
    ConfirmDialogDesc desc = {
        .title = "Delete world",
        .message = "Delete this world and everything in it? This cannot be undone.",
        .confirm_label = "DELETE",
        .cancel_label = "CANCEL",
        .confirm_role = UI_ROLE_DANGER, // UI_ROLE_ACTIVE for a non-destructive action.
        .on_result = OnDeleteWorldAnswer,
        .user_data = &s_world_to_delete,
    };
    if (!ConfirmDialog_Open(&desc))
    {
        // Another dialog is already open (or the markup failed to load): ignore, or report in the status text.
    }
}
```

Messages are word-wrapped into at most four rows (about 100 characters); button captions are limited to 15 characters.

## Working Conventions

Follow [CONVENTIONS.md](../CONVENTIONS.md) for C naming, indentation, initialisation, spacing, and file naming. Keep public declarations in the appropriate `include/` module header and implementations in the matching `src/` area.

Prefer existing subsystem helpers over ad-hoc state or duplicated UI construction. Keep generated build output under `build/` and do not add generated CMake files to source directories.

## Existing Documentation

- [README.md](../README.md) contains the original raylib-template setup notes and still has application placeholders.
- [CONVENTIONS.md](../CONVENTIONS.md) contains the repository's C and file naming conventions.
- [OWNERSHIP.md](../OWNERSHIP.md) documents manual memory and collection ownership rules.
- [PERFORMANCE_TECHNICAL_ANALYSIS.md](PERFORMANCE_TECHNICAL_ANALYSIS.md) records the performance optimisation analysis and reported results.
- [UI_STYLE_GUIDE.md](UI_STYLE_GUIDE.md) is the UI standard: colour roles, typography, spacing and component patterns.
- [AGENTS.md](../AGENTS.md) contains repository-specific instructions for automated coding work.
