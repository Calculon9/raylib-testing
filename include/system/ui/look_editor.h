#ifndef LOOK_EDITOR_H
#define LOOK_EDITOR_H

#include "system/ui/ui_loader.h" // UIBinding
#include "system/view_host_system.h"

// The look editor: the STYLES, LOOK and EFFECTS tabs of the Visual panel (visual_panel.xml). STYLES picks a render
// style and an effects preset and saves the live values as one; LOOK tunes the live style's values; EFFECTS tunes the
// live effects. The tabs' elements live in the host panel's markup; this module resolves their bindings, wires them
// and keeps their labels current, so the panel that hosts them carries no look code of its own.

// Resolve a look binding name ("style.<key>", "fx.<key>", "style.save_name", "fx.save_name"); a binding of kind
// UI_BIND_SRC_NONE when the name is not one of them.
UIBinding LookEditor_ResolveBinding(const char *binding_string);

// Wire the look tabs' elements in `host` (loaded already): chips, slider fields, the palette row and SAVE AS. `host` is
// remembered for finding elements and re-laying out after a save, until LookEditor_Reset.
void LookEditor_Register(ViewHostSystem *host);

// Refresh the labels that change with the live values (the "*" edited mark, the palette name). Call once per frame,
// before the host is drawn.
void LookEditor_Refresh(void);

// Forget the host and clear the cached text (the host panel is being destroyed).
void LookEditor_Reset(void);

#endif
