# UI Style Guide

The single reference for how every UI region looks and how to build it. Every panel, strip,
toolbar and popup follows it. No region chooses its own colours or sizes.

Companions: [`UI_MARKUP_SYNTAX.md`](UI_MARKUP_SYNTAX.md) (tags and attributes),
[`guide/ui-layout-and-style.md`](guide/ui-layout-and-style.md) (sizing model; other subsystems are indexed in [`REPOSITORY_GUIDE.md`](REPOSITORY_GUIDE.md)). The Entity Manager's PHYS / FLAGS / COMP
tabs are the reference look.

Every region (toolbar, info and detail strips, popup, State Manager, World Manager, Performance panel) follows it.

---

## 1. Principles

1. **Roles, not colours.** Fill and text always come as a pair from a colour role. Markup and C name the
   role (or a surface that maps to one). They never name a colour.
2. **One dark colour.** The panel background (`panel_background`, Harbor #1C3A43) is the only dark
   decorative colour. Do not add dark strips, bands or boxes as decoration.
3. **One continuous sheet, cards for fields.** Content sits on one sage sheet with no bordered boxes. A group
   of fields is a teal CARD on the sheet (section 5). Everything else (chip grids, buttons) stays on the sheet
   under a title. Blocks are separated by 6 px of space.
4. **Shared constants only.** No per-region pixel sizes or colours. If a size is needed twice, it is a
   constant.
5. **Same control, same look, everywhere.** A read-only field looks the same in every panel.

## 2. Colour roles (Harbor values)

`UIColourRole` in `include/system/ui_palette.h` (implemented in `src/engine/system/ui_palette.c`). Resolve with `UIPalette_GetRoleColours(palette, role)`,
which returns `{ fill, text, border }`.

| Role | Fill | Text | Border | Use | Markup |
| --- | --- | --- | --- | --- | --- |
| `UI_ROLE_SHEET` | sage #78AA9E | ink #0A1418 | none | Content area of every panel and popup | `surface="container"` with `border="none"` |
| `UI_ROLE_HEADER` | light sage #9CC4B9 | black | 2 px coral #DA7560 rule below (amber in multi-selection) | Entity / World panel header | `PanelShared_HeaderBind` |
| `UI_ROLE_INPUT` | cream #EFDDB8 | ink | #1C3A43 | Editable text fields | `<TextField io="safe">`, `<Textbox>` |
| `UI_ROLE_READONLY_INPUT` | dimmed cream #CFC5A8 | ink | #6E8F86 | Every read-only field, everywhere | `io="readonly"` (automatic) |
| `UI_ROLE_INACTIVE` | dark teal #3A665E | cream | #1C3A43 | Inactive tab, OFF toggle or chip, scrollbar track. Inside a card it resolves to the sheet fill with ink text | `surface="inactive"` |
| `UI_ROLE_CARD` | dark teal #3A665E (`inactive_fill`, shared with INACTIVE; a distinct role so it can diverge) | cream #EFDDB8 (`text_on_dark`) | #1C3A43 | A group of fields on the sheet | `surface="card"` (or `style="card"`) |
| `UI_ROLE_ACTIVE` | amber #DC9E46 | ink | none | Active tab, ON toggle or chip, primary action | `surface="button"` |
| `UI_ROLE_DANGER` | coral #DA7560 | ink | none | Delete / remove | `surface="danger"` |

**World colours.** The game world has its own palette entries, resolved together by
`UIPalette_GetWorldColours(palette)` (a `UIWorldColours` group, not UI control roles):

| Entry | Harbor | Use |
| --- | --- | --- |
| `world_background` | recessed #12262C (panel_background x 0.65) | The world viewport clear (the root world's empty space) |
| `world_cell_fill` | parchment #E8E0C6 (the colour cells have always had) | Default cell fill |
| `world_cell_line` | olive #606C38 at alpha 150 | Cell grid lines and the world border |
| `world_grid_line` | #677A48 at alpha 150 | Universe grid lines over `world_background` |
| `world_axis_x`, `world_axis_y` | #DC7864, #588E83 at alpha 220 | Universe axes |
| `world_camera_marker` | amber #DC9E46 (the palette's `button_fill`) at alpha 128 | Universe camera marker (5 px square) |

Rules: the world viewport is `world_background`, never `panel_background` (the UI chrome). Only the viewport
rectangle uses it; the band below the viewport stays `panel_background`. The default cell fill is its own entry,
not `input_fill`. It is only a default: a per-cell colour or tile, when added, overrides it at the single
resolve point `CellFillColour` in `world_renderer.c`. The grid line and axis values are the old line colours
pre-compensated for the darker background, so the blended lines look as they did on the panel colour.
Other palettes use the same rule: background = panel_background x 0.65.

Panel background: `panel_background` #1C3A43, behind `ViewHost` and `View` (`surface="panel"`).
`muted_text` (#7C5721) is not a role. Use it only for the x/y prefixes and `unit=` suffixes drawn on cream.

Two-state controls (tabs, chips, toggles, tool buttons) take ACTIVE when on and INACTIVE when off, via
`UIElement_ApplyRoleColours(element, palette, on ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE)`. Never pair a role's fill with a different role's text.

## 3. Typography

| Element | Font | Colour |
| --- | --- | --- |
| Section title (`style="title"`) | FONT_LARGE, one 16 px row (`ui_title_size`) | `text` ink, starts 10 px from the bar's left edge |
| Everything else | FONT_MEDIUM | paired role text |
| Field label | FONT_MEDIUM | `text` (ink), or card text inside a card |

The title's accent bar is a 4x16 px amber bar at the left (`UI_TITLE_BAR_WIDTH_PX`, `UI_TITLE_BAR_HEIGHT_PX`,
`UI_TITLE_TEXT_INDENT_PX` in `include/ui/ui_metrics.h`, the one home for UI pixel constants).
Section titles are UPPER CASE. The folding happens once, in `CreateUILabelTitleDefault`, so write titles in any case in markup (`<Label text="Physics" style="title" />`) and every title, including C-built ones, renders upper case.

Labels are short and match the code name. Abbreviate consistently: `Accel.`, `Ang. vel.`, `Res`,
`Occu`. Flag and chip labels are upper case. Menu items that name a catalogue entry stay lower case.

## 4. Spacing and sizes

| Constant | Value | Meaning |
| --- | --- | --- |
| `ui_standard_control_size` | 25 px high | Every row, button, tab and field |
| `ui_standard_stack_spacing` | 3 px | Gap between controls inside a section |
| `ui_view_stack_spacing` | 6 px | Gap between a panel's top-level blocks and between sections |
| `ui_section_padding` / `ui_host_padding` | 6 px | Sheet padding / panel inset (root 5 + 1) |
| `ui_standard_textfield_label_width` | 118 px | Label column of every `<TextField>` |
| `ui_standard_tab_padding` | 3 px horizontal | Padding each side of a tab or tab-like option; width = text width + this on both sides. `ui_standard_button_padding` (1 px) stays the padding of ordinary buttons and labels, and is too tight for tabs. |
| `ui_title_size` | 16 px high | Section title row |
| `ui_standard_icon_button_size` | 34 x 25 px | Icon-only tool and toggle buttons; markup writes `size="icon"` |
| `ui_strip_host_padding` | 5 px horizontal | Root inset of the single-row info and detail strips |
| `UI_HEADER_TITLE_HEIGHT_PX` / `UI_HEADER_SUB_HEIGHT_PX` | 20 / 17 px high | Panel header title and sub lines; markup writes `size="header-title"` / `size="header-sub"` |
| `UI_ACTION_REMOVE_WIDTH_PX` / `UI_ACTION_ADD_WIDTH_PX` | 78 / 48 x 25 px | COMP REMOVE / ADD buttons; markup writes `size="action-remove"` / `size="action-add"` (C writes the same constants on a flip) |
| `UI_POPUP_WIDTH_PX` | 188 px wide | Popup menu host; markup writes `size="popup"` |
| `UI_DIALOG_WIDTH_PX` | 320 px wide | Confirmation dialog sheet (height hugs); markup writes `size="dialog"` |
| `UI_SCROLLBAR_*` / `UI_LIST_SCROLLBAR_*` | 6 / 4 / 20 px; 4 / 12 px | View scrollbar width, inset and minimum thumb; list scrollbar width and minimum thumb |

Every `UI_*_PX` pixel constant (titles, grid chips, wrap tolerance, textbox text gap, vector prefix, unit gap, ellipsis, header rule, border-weight limit, named sizes, scrollbars) lives in `include/ui/ui_metrics.h`; the `Size` / `Layout` / padding globals above live in `ui_system.c`.


All authored lengths are UI pixels. Do not write a pixel literal in markup or C when a constant above
fits. Omit `size=` and let the element default (`ui_standard_control_size`) and `width="fill"` apply.

## 5. Component patterns

**Panel.** `ViewHost` (dark `panel_background`) holds: a header (if the panel has a selection), a tab row,
then one `View` per tab. Each `View` is the sheet: `surface="container" border="none" padding="6"`.
Field groups inside are `surface="card" padding="6"` containers. Chip sections are
`surface="transparent" padding="0"` containers on the sheet.

**Section.** `<Label text="..." style="title" />` followed by its rows. 3 px between rows, 6 px between
sections.

**Tab row.** A `ViewSelector` whose `<Option>`s are `width="hug"`. Active tab ACTIVE, others INACTIVE. Each tab is as wide as its text plus the standard tab padding (`ui_standard_tab_padding`) on both sides, so tabs hug their text. Tabs carry no per-tab pixel `size=`, and the row is not split into equal columns (equal columns made `FLAGS` and `SHAPE` too cramped at 315 px). The same rule applies to any tab-like option.

**Text field.** `<TextField label="..." type=... io=... binding=... />`. 118 px label column, input fills
the rest. Editable = INPUT, `io="readonly"` = READONLY_INPUT automatically.
- Vector (`type="vector2"`): the default stacked field layout gives x over y with muted prefixes.
- Unit: `unit="rad"` draws a muted suffix inside the field.
- Numbers use fit-to-field formatting (drops decimals, then compact scientific) at draw time.
- Non-numeric read-only text wider than its one-row box is drawn cut short with "..." at draw time (the stored text is unchanged). Editable fields and numeric fields are not affected.

**Chip grid (on/off sets).** `<Container layout="inline_wrap" columns="2" gap="5,3">` of `<Button>`s bound
to a flag. ON = ACTIVE, OFF = INACTIVE. A label too wide for a half cell spans the whole row
automatically.

**Card.** `<Container surface="card" padding="6" layout="stack" width="fill" height="hug">` (CARD role, 6 px
padding on all sides = `ui_section_padding`). The heading (`style="title"`, amber accent bar, cream text) sits
inside the card, then the standard 25 px rows with 3 px gaps. The 118 px label column is measured from the
card's inner left edge. Cards are separated by the standard 6 px view gap. Labels, titles, `<TextField>` labels
and transparent notes inside inherit the cream text. The fields keep the standard INPUT and READONLY_INPUT
styles, and the x/y prefixes and units stay `muted_text`.
- **Card or sheet?** Use a card for a group of fields (PHYS Physics and Transform, SHAPE, TREE, World Manager
  groups, COMP components). Keep chip grids and action buttons (DELETE) on the sheet under a title, never
  inside a card (FLAGS is all sheet).
- **Mixed sections.** A section that mixes fields and chips goes in a card. An OFF chip inside a card resolves
  to the sheet fill with ink text (the `in_card` flag stamped at load, applied by `UIElement_ApplyRoleColours`),
  so it stays visible on the teal. ON chips stay ACTIVE amber. Views never set these colours.
- **Presets.** Write `<View style="sheet">` for a panel sheet, `<Container style="card">` for a card,
  `style="section"` for a transparent titled group on the sheet and `style="chip-grid"` for a two-column chip
  grid. An authored attribute overrides the preset's value (see UI_MARKUP_SYNTAX.md, "Style presets").

**Actions.** Primary action `surface="button"` (ACTIVE). Delete / remove `surface="danger"` (DANGER). A
button inside a card that is not itself a card control needs an explicit `surface=` so it does not
inherit cream text.

**Icon tool / toggle button.** `<Button>` with `binding=` and an `on_draw` glyph in `ui_icons.c`. ON =
ACTIVE, OFF = INACTIVE (teal tile, cream glyph). The glyph draws in the button's own font colour (the role
text), never its own. Tiles are `size="icon"`. Groups are separated by a parent with `layout="view_stack"`
(6 px), with no divider element.

**Read-only strip.** One or more `<Textbox io="readonly">` fields in an `inline` row, each `width="fill"`
(the row is shared equally) at the standard 25 px height, with the `ui_strip_host_padding` inset.
READONLY_INPUT. Content is plain text composed in C.

**Popup menu.** Floating over the world. Dark panel frame, tab row, sage sheet. Rows are `width="fill"`
at 25 px, so the only authored width is the popup ViewHost. Category rows are INACTIVE and become ACTIVE
while their submenu is open. Leaf actions are ACTIVE. Submenus are sheets placed with a percent offset
(`offset="1,0" offset-mode="percent"`). Floating sheets are the one place a sheet has a border: 1 px in
the `panel_background` colour, so the sheet has an edge over the world.

**Confirmation dialog.** A modal "are you sure?" prompt (`ConfirmDialog_Open`, `confirm_dialog.xml`). Use it before an action that discards work or cannot be undone (load, delete world), not for routine choices. It is a floating sheet centred in the game viewport: the standard sage sheet at `size="dialog"` with the popup's 1 px `panel_background` outline, an accent-bar title (`style="title"`, upper case), the message as plain Labels (word-wrapped in C into at most four rows, about 100 characters in all), and a button row of two equal buttons. CANCEL is always INACTIVE and sits on the left. The confirm button sits on the right and takes ACTIVE for a normal action or DANGER (coral) for one that destroys data; the caller names the role, never a colour. Enter confirms, Esc cancels, and a click outside the sheet does nothing. While it is open it blocks all other input (world, toolbar, panels, popup and hotkeys); the simulation keeps its running or paused state. Keys: `confirm_dialog` (root), `confirm_sheet`, `confirm_title`, `confirm_line_0..3`, `confirm_cancel`, `confirm_ok`.

**Choosing a control.** A number, or an ordered set (a grid size, a band count), is a slider field. Two to
four unordered options are chips in one row, so every option and the current one are visible. A longer
unordered list is a dropdown: a button showing the current entry (`Dropdown_Open` in `dropdown.h`,
`dropdown.xml`), with `<` and `>` beside it where stepping through the entries is useful (styles,
palettes). An open list previews the hovered entry live where that makes sense; Esc or a click
elsewhere closes it without a pick, and the owner puts the previous state back.

**Fold and dropdown marks.** One family of marks: the same small filled triangle in the button's text
colour, drawn by `ui_icons.c` (never typed as `>` or `v`). The **fold mark** sits at the LEFT of a
header whose card folds, in the caption's first character cell (the caption starts with two spaces): it
points right while folded and down while open (`UIIcon_DrawFoldClosed` / `UIIcon_DrawFoldOpen`; the
Entity Manager's COMP cards). The **dropdown mark** sits at the RIGHT edge of a button that opens a list
and always points down (`Dropdown_MarkButton`). The side tells them apart: left folds, right opens a list.

**Card order: kind, amount, shape.** In a card that tunes one effect, the choice that decides what the
other settings mean comes first (the dither pattern, the grain's MONO / COLOUR, the mask layout), then the
amount that turns it on, then the values that shape it. Picking a kind while the effect is off switches
the effect on, so the pick shows at once.

**Dimmed fields.** A field whose value has no effect at the moment (the dither scale while there is no
dither) is drawn in the READONLY_INPUT look but stays editable (`TextBoxData.dimmed`, set by the panel
that owns it), so a field that looks live always is.

**Scrollbar.** Track INACTIVE fill, thumb INACTIVE text colour (cream). Drawn by `view_host_system.c`.

**Panel header.** `PanelShared_HeaderBind`: HEADER fill, black text, 2 px coral rule, amber in
multi-selection.

**No-selection state.** A panel with no target keeps its full structure (header, tabs, views, cards).
Every field shows the placeholder `UI_NO_VALUE_TEXT` (`"-"`, never `0`, because zero is real data), in
both boxes of a stacked vector, and is locked read-only (`PanelShared_SetFieldsLocked`, so it takes the
READONLY_INPUT style). Flag chips read OFF and do nothing. Lists show their existing empty-state lines.
Actions with nothing to act on (DELETE, ADD) are hidden, not greyed out, and there is no disabled-button
role.

## 6. Do and don't

| Do | Don't |
| --- | --- |
| Name a role or surface; let the loader pair the text | Set `colour_fill` and `font.colour` independently |
| Use `io="readonly"` for read-only fields | Draw your own dimmed field |
| One sage View per tab, field groups as cards | Wrap sections in bordered sage boxes, or put chip grids in cards |
| `style="title"` for every heading | Make a dark strip or band behind a heading |
| Stack vectors, put units inside the field | Put "(m/s)" in labels or inline x,y pairs |
| 2-column chip grid for on/off sets | A vertical list of full-width toggle buttons |
| Reuse `ui_standard_*` constants | Write `size="263,25"`, `padding="8"` or `offset="175,0"` |
| Size tabs to their text plus the standard padding | Give tabs pixel widths or equal columns |
| Short labels matching code names | Long or reworded labels |
| Use `muted_text` only for prefixes and units | Use brown for toggles, tabs or text |

## 7. How to apply it

**Markup**
- Panel view: `<View ... surface="container" border="none" padding="6">` then card containers
  (`surface="card" padding="6"`) for fields and transparent containers (`surface="transparent" padding="0"`)
  for chip grids.
- Heading: `<Label text="Physics" style="title" />`.
- Field: `<TextField label="Ang. vel." type="float" io="readonly" binding="..." />`; vector:
  every field is stacked by default (`field-layout="inline"` opts a row out); unit: add `unit="rad"`.
- Chips: `<Container layout="inline_wrap" columns="2" gap="5,3">` with `<Button type="simple" binding=... />`.
- Card or action colour: `surface="card"`, `"inactive"`, `"button"` or `"danger"`. Text colour always comes from the surface role; there is no per-element ink override.

**C**
- Role colours: `UIPalette_GetRoleColours(palette, UI_ROLE_xxx)` returns fill, text and border together.
- Two-state controls: `UIElement_ApplyRoleColours(element, palette, active ? UI_ROLE_ACTIVE : UI_ROLE_INACTIVE)`.
- Surface style (fill, border, weight and paired text): `UIPalette_GetSurfaceStyle(palette, surface)`.
- Setting a whole element to a role: `UIElement_ApplyRoleColours(element, palette, role)` (fill, border and role text; the only way a panel recolours a live element).
- Headers: `PanelShared_HeaderBind`.
- New palettes must define every role. Never read palette fields in a panel to build a pair by hand.

## 8. Intentional exceptions

- **Diagnostics dashboard and debug overlays** (`diagnostics.c`, UI-borders outline, viewport debug grid) are
  developer tools drawn over the world with raylib primitives. They are not part of the standard.
- **World-space drawing** (selection boxes, gizmos, tile colours, the cell-paint swatch) is game content,
  not UI chrome. The cell-paint tool glyph shows the active tile's own colour by design.
