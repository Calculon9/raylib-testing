# UI Layout, Sizing and Style

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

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
so the pass now only serves rows that opt out with `field-layout="inline"` (none in the shipped markup today). A stacked `vector2` row is two control rows + the 3 px stack gap tall; its single
textbox (`stacked_vector`) is drawn by `DrawStackedVectorClipped` in `ui_renderer.c` as two x / y
component boxes, so the buffer, binding and editing path are unchanged (see `UI_MARKUP_SYNTAX.md`).

### UI style (surfaces, borders, spacing)

The full standard (colour roles, typography, spacing, component patterns, do/don't) is written down in [UI_STYLE_GUIDE.md](../UI_STYLE_GUIDE.md); that guide is the single reference. This section describes the shared code that implements it.

The editor style is set once in the shared layer (`ui_palette.c/.h` palettes, roles and surface styles,
`ui_system.c` size and layout constants, `ui_metrics.h` pixel constants,
`ui_constructors.c`, `ui_loader.c`, `view_host_system.c`, `ui_renderer.c`):

- **Surfaces.** `ViewHost`/`View` use `UI_PALETTE_SURFACE_PANEL` (dark `panel_background`,
  no border). Panel views are one continuous sheet (`container_fill`, no border,
  `ui_section_padding` = 6 px) whose sections are transparent containers.
  Untitled containers are transparent layout boxes. Text-field rows and their labels are
  transparent; inputs use the `input` surface; buttons the `button` surface; destructive
  buttons the `danger` surface (`button_danger_fill`, set in every palette). Grouped field
  sections (PHYS, LOOK, COLLIDER, TREE, World Manager, COMP) are cards: the `card` surface, the CARD colour role (see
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

