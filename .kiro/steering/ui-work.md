---
inclusion: fileMatch
fileMatchPattern: ["src/engine/ui/**", "src/engine/system/ui/**", "include/ui/**", "include/system/ui/**", "**/*.xml"]
---
# UI work

- Follow `docs/UI_STYLE_GUIDE.md` (colour roles, typography, spacing, component patterns, naming: labels match the
  code field name, UK English, angles in degrees).
- Markup reference: `docs/UI_MARKUP_SYNTAX.md` (tags, attributes, sizing, layout, bindings). Search it for the tag or
  attribute you need.
- Bind fields with the shared helpers in `panel_shared.c` (`PanelShared_BindDynamicFields`, `PanelShared_SetPrecisions`)
  rather than new per-panel loops. Floats show 2 decimals unless the field needs otherwise.
- Kind-neutral cards serve 2D and 3D bodies alike: rows that differ by kind are a pair under one label, with the other
  kind's row hidden.
