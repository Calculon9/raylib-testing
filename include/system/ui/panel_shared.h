#ifndef PANEL_SHARED_H
#define PANEL_SHARED_H

// Behaviour shared by the Entity Manager and the World Manager: flag families and the bulk-edit
// walker, the tinted header block, the multi-select field lock and small selection helpers.

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "system/view_host_system.h"
#include "ui/ui.h"
#include "ui/binding.h"
#include "world/target_resolver.h"
#include "physics/newtonoid.h"
#include "system/viewport_system.h"
#include "system/ui/ui_loader.h"

// Which bitmask on a selection member a flag button targets (entity fields, world or cell).
typedef enum FlagFamily
{
    FLAG_FAMILY_ROLE,           // Exclusive entity role
    FLAG_FAMILY_CAPABILITY,
    FLAG_FAMILY_CONSTRAINT,
    FLAG_FAMILY_STATUS,
    FLAG_FAMILY_COLLISION_MASK,
    FLAG_FAMILY_WORLD,
    FLAG_FAMILY_CELL,
} FlagFamily;

// Flag button binding: pairs a markup button id with its underlying bitflag, so one table per family
// holds both. `family` is assigned when the button is wired (PanelShared_WireFlags).
typedef struct FlagButton
{
    const char *id;
    uint32_t flag;
    UIElement *button;
    FlagFamily family;
} FlagButton;

// Tally of a bulk walk: how many targets the action applies to, and how many of those are ON.
typedef struct FlagTally
{
    int applicable;
    int on;
} FlagTally;

// The five exclusive entity roles OR'd together (the ROLE family clears this whole group on a click).
#define PANEL_SHARED_ROLE_MASK (ENTITY_ROLE_WALL | ENTITY_ROLE_NEWTONOID | \
                                ENTITY_ROLE_PROJECTILE | ENTITY_ROLE_EFFECT | ENTITY_ROLE_CAMERA)

// Pack a family and flag bit into the int key a flag button's query binding carries. Flag bits are
// all below 1 << 16, so the family lives in the upper half.
#define PANEL_FLAG_KEY(family, flag) (((int)(family) << 16) | (int)(flag))

// PANEL_HEADER_RULE_PX (the coral rule under every header block) lives in ui/ui_metrics.h.

// Header block: a tinted container with a large title and a medium sub-line.
typedef struct PanelHeader
{
    UIElement *box;              // container whose fill is tinted in multi-select
    UIElement *title;            // FONT_LARGE title textbox
    UIElement *sub;              // FONT_MEDIUM sub-line textbox
    ColourRgba default_fill;     // box fill captured at bind time (restored when untinted)
    const UIPalette *palette;    // owning host's palette (tint and ink colours)
} PanelHeader;

// Resolve an ENTITY ref to its live entity, or NULL for a wrong-kind or stale ref.
Newtonoid2d *PanelShared_ResolveEntityRef(TargetRef ref);

// Collapse a tally to the toggle state: 0 off, 1 all on, else a packed "<on>/<applicable>" count.
int PanelShared_TriState(int applicable, int on);

// Read / write the bitmask a family targets on one selection member. False for a wrong-kind or stale ref.
bool PanelShared_ReadFlags(TargetRef ref, FlagFamily family, uint32_t *out);
bool PanelShared_WriteFlags(TargetRef ref, FlagFamily family, uint32_t value);

// Visit every applicable member of a family, tallying `bit`; when `apply` is true also writes `value`.
// The WORLD family falls back to the context world when the set holds no world and no cell.
FlagTally PanelShared_WalkFlag(FlagFamily family, uint32_t bit, bool apply, bool value);

// Is-set query shared by every flag family (key from PANEL_FLAG_KEY): 0 off, 1 on, else mixed pack.
BindingValue PanelShared_QueryFlag(int key);

// Acquire each entry's button (by its id) from the loaded tree and wire the click handler plus the
// "<label>: ON/OFF" query.
void PanelShared_WireFlags(UIElement *root, FlagButton *buttons, size_t count, FlagFamily family);

// Forget the button element references of a flag table (called when the panel is destroyed).
void PanelShared_ResetFlagButtons(FlagButton *buttons, size_t count);

// Click handler for every flag button: clears the flag when on for every applicable target, else sets it.
void PanelShared_HandleFlagClick(UIElement *button);

// Bind a header block to its three markup ids (FONT_LARGE title) and capture the default fill.
// `palette` is the owning host's palette (NULL uses the active palette).
void PanelShared_HeaderBind(PanelHeader *header, UIElement *root, const UIPalette *palette,
                            const char *box_id, const char *title_id, const char *sub_id);

// Tint the header amber (several targets) or restore the default fill; ink is the dark text colour.
void PanelShared_HeaderSetTint(PanelHeader *header, bool tinted);

// Lock (read-only) or unlock editable fields by swapping SAFE_IO <-> O. `cached` holds the last state.
void PanelShared_SetFieldsLocked(UIElement **fields, size_t count, bool *cached, bool locked);

// Set a button's authored and drawn text together (no binding on the button).
void PanelShared_SetButtonText(UIElement *button, const char *text);

// Set up one chip of a list built from data (a markup slot filled from C): its label, its click handler with
// `user_data`, and a BIND_INT `query` (keyed by `key`) that the view host's binding refresh reads every frame to show
// the chip ACTIVE (1) or INACTIVE (0). Any binding already on the chip is replaced. NULL-safe.
void PanelShared_SetupBoundChip(UIElement *chip, const char *label, UIEventHandler on_click, void *user_data,
                                BindingQueryFn query, int key);

// Show exactly one of a host's views by index (-1 shows none).
void PanelShared_ShowOnlyView(ViewHostSystem *host, int view_index);

// Last member of `kind` in the SelectionSet (the "primary of that kind"). False when none.
bool PanelShared_PrimaryOfKind(TargetKind kind, TargetRef *out);

// Number of SelectionSet members of `kind`.
int PanelShared_CountKind(TargetKind kind);
// ---- The COLLIDER card's chosen piece, shared by the 2D and 3D field modules (one card, one chosen piece) ----------
// The chosen piece clamped to a collider of `piece_count` pieces (0 when it has none). Clamped wherever it is read, as
// the stored index outlives the selection it was chosen on.
int PanelShared_ChosenPiece(int piece_count);
// Choose piece `index` (clamped into [0, MAX_COLLIDER_PIECES - 1]); the reader clamps it again to the pieces it has.
void PanelShared_ChoosePiece(int index);
// After piece `removed` was taken out: choose the piece before it (or the first when it was the first).
void PanelShared_ChoosePieceAfterRemove(int removed);
// Write the chip text "Piece <index + 1> of <count>: <shape>" to `buffer` (snprintf contract: returns the length it
// wanted, so the caller can append to it while it fits).
int PanelShared_PieceText(char *buffer, size_t size, int index, int count, const char *shape);

// Everything a markup-driven panel needs to go from a markup file to a mounted view host.
typedef struct PanelMarkupDesc
{
    const char *file;                        // UI_COMPONENTS_DIR "/x.xml"
    ViewportRegion *viewport;                // Dock region the host is built against
    Vector2d host_padding;                   // Root padding of the host
    UIBindingResolver resolve_binding;
    UICommandResolver resolve_command;
    UIViewTypeResolver resolve_view_type;
    ViewSelectionCallback on_view_selected;  // Called by the selector when a tab is chosen
} PanelMarkupDesc;

// Load the panel markup, build its host (root, views, tab selector) and show the initial view.
// `*out_selector` is assigned BEFORE the initial view is selected, so the selection callback can
// already read it; it is NULL when the markup declares no tabs. `*out_root` receives the loaded
// markup root for the caller's id-registration pass. Returns NULL (nothing leaked) on failure.
ViewHostSystem *PanelShared_BuildFromMarkup(const PanelMarkupDesc *desc, ViewSelector **out_selector,
                                            UIElement **out_root);

// Look up an element by id in a loaded tree. A miss is logged once as "<panel_name>: id '<id>' not
// found in markup" and returns NULL, so every caller can null-guard and degrade to an inert element.
UIElement *PanelShared_Find(UIElement *root, const char *panel_name, const char *id);

// Set the display precision (decimal places) of a bound textbox. The loader attaches bindings with
// the default precision of 0, which would show a float as a whole number, so each panel sets the
// precision it wants after loading. A NULL element or one without a binding is ignored.
void PanelShared_SetPrecision(UIElement *textbox, int precision);

// One row of a field-binding table: the markup id of a textbox, where to store the found element (may be
// NULL when the caller does not keep it), and how to bind it.
typedef struct PanelFieldRow
{
    UIElement **slot;      // Receives the found element (NULL to not keep it); set even when the id is missing (to NULL)
    const char *id;        // Markup id of the textbox
    BindingValueType type; // Value type of the dynamic binding
    int precision;         // Decimal places shown for a float (0 for non-floats)
    int key;               // Opaque key passed to the query and write callbacks
} PanelFieldRow;
// Find each row's textbox (a miss is logged by PanelShared_Find and the row skipped) and bind it dynamically
// to `query` / `write` with the row's type, precision and key (BindTextboxDynamic).
void PanelShared_BindDynamicFields(UIElement *root, const char *panel_name, const PanelFieldRow *rows, size_t count,
                                   BindingQueryFn query, BindingSinkFn write);
// One row of a precision table: a textbox id and the decimal places to show.
typedef struct PanelPrecisionRow
{
    const char *id;
    int precision;
} PanelPrecisionRow;
// Find each row's textbox (a miss is logged and skipped) and set its display precision (PanelShared_SetPrecision).
void PanelShared_SetPrecisions(UIElement *root, const char *panel_name, const PanelPrecisionRow *rows, size_t count);
// Select `desired` on a selector without losing the remembered tab: ViewHostSystem_SelectView fires
// the panel's selection callback, which would overwrite `*remembered_tab` with the forced view.
void PanelShared_SelectViewKeepingTab(ViewSelector *selector, size_t desired, int *remembered_tab);

// Write the static "values: primary only" caption into a read-only note Textbox (a Textbox value=
// attribute would be parsed as a number). NULL-safe.
void PanelShared_SetNoteText(UIElement *note);

#endif
