/**********************************************************************************************
 *
 * CONFIRM DIALOG
 *
 * Generic modal confirmation dialog (see include/system/ui/confirm_dialog.h for the contract).
 * The layout is authored in confirm_dialog.xml and loaded like every other panel: the loader builds
 * the tree, a ViewHost mounted on the game viewport owns the real root, and this file re-acquires
 * the elements by id, wires the two buttons and fills in the text.
 *
 * Modal input is ONE central gate: UpdateInputSystem calls ConfirmDialog_Update INSTEAD of the normal
 * route chain while a dialog is open, and ResolveUIRootTarget restricts hit-testing to this dialog's
 * tree, so no click, hover, drag, wheel or hotkey can reach anything behind it.
 *
 **********************************************************************************************/
#include "system/ui/confirm_dialog.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "raylib.h"
#include "common/common.h"
#include "input/drag_interaction.h"
#include "math/cvectors2d.h"
#include "memory/cmemory.h"
#include "system/systems.h" // ProcessUIInput
#include "system/ui/panel_shared.h" // PanelShared_Find / PanelShared_SetButtonText
#include "system/ui/popup_menu.h"   // HidePopupMenu
#include "system/ui/ui_loader.h"
#include "system/ui_palette.h"
#include "system/ui_system.h"       // ui_section_padding, UpdateUISpace
#include "system/view_host_system.h"
#include "system/viewport_system.h" // game_viewport
#include "ui/cfont.h"
#include "ui/ui_input.h"            // ClearUIFocus

//----------------------------------------------------------------------------------
// Module Constants Definition (local)
//----------------------------------------------------------------------------------
#define CONFIRM_LINE_BYTES (int)sizeof(String64) // A message line is stored in a Label, which holds this much.

// Root spacing of the host: the markup root carries no children spacing of its own.
static const Layout confirm_dialog_root_spacing = UI_SPACING_NONE;

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------

// The open dialog's request. Lives here (not in the UI tree) so it survives a UI rebuild.
static struct
{
    bool open;
    char title[CONFIRM_DIALOG_TITLE_MAX];
    char message[CONFIRM_DIALOG_MESSAGE_MAX];
    char confirm_label[CONFIRM_DIALOG_LABEL_MAX];
    char cancel_label[CONFIRM_DIALOG_LABEL_MAX];
    UIColourRole confirm_role;
    ConfirmDialogResultFn on_result;
    void *user_data;
} s_dialog = {0};

// The UI built from confirm_dialog.xml (all NULL until ConfirmDialog_Init).
static ViewHostSystem *s_host = NULL;
static UIElement *s_sheet = NULL;
static UIElement *s_title = NULL;
static UIElement *s_lines[CONFIRM_DIALOG_MAX_LINES] = {0};
static UIElement *s_cancel_button = NULL;
static UIElement *s_confirm_button = NULL;

//----------------------------------------------------------------------------------
// Loader resolvers (the dialog markup carries no bindings, actions or views)
//----------------------------------------------------------------------------------

// Every binding name resolves to NONE.
static UIBinding ConfirmDialog_ResolveBinding(const char *binding_string, UILoaderContext *ctx)
{
    (void)binding_string;
    (void)ctx;
    return (UIBinding){.kind = UI_BIND_SRC_NONE};
}

// Every action name resolves to none (the buttons are wired in C).
static int ConfirmDialog_ResolveCommand(const char *cmd_string, UILoaderContext *ctx)
{
    (void)cmd_string;
    (void)ctx;
    return 0;
}

//----------------------------------------------------------------------------------
// Text helpers
//----------------------------------------------------------------------------------

// Copy `source` (or `fallback` when NULL) into a bounded destination buffer, always terminated.
static void ConfirmDialog_CopyText(char *destination, size_t capacity, const char *source, const char *fallback)
{
    snprintf(destination, capacity, "%s", source ? source : fallback);
}

// Word-wrap `text` into `lines` (CONFIRM_DIALOG_MAX_LINES rows of CONFIRM_LINE_BYTES) so no row exceeds
// `max_chars` characters. Rules: words are separated by spaces, an explicit '\n' starts a new row, a word longer
// than a row is split, and when the text needs more rows than exist the last row is cut and ends in "...".
// Returns the number of rows used (0 for an empty message). Pure string work into the caller's buffer.
static int ConfirmDialog_WrapMessage(const char *text, int max_chars,
                                     char lines[CONFIRM_DIALOG_MAX_LINES][CONFIRM_LINE_BYTES])
{
    int row = 0;     // Index of the row being filled.
    int length = 0;  // Characters already in that row.
    bool started = false; // True once the first character has been placed (so an empty message uses 0 rows).
    bool truncated = false;
    for (int i = 0; i < CONFIRM_DIALOG_MAX_LINES; i++)
    {
        lines[i][0] = '\0';
    }

    const char *cursor = text;
    while (cursor && *cursor != '\0' && !truncated)
    {
        if (*cursor == '\n')
        {
            // Explicit break: move to the next row (a break after the last row ends the text).
            if (row + 1 >= CONFIRM_DIALOG_MAX_LINES)
            {
                truncated = cursor[1] != '\0';
                break;
            }
            row++;
            length = 0;
            cursor++;
            continue;
        }
        if (*cursor == ' ')
        {
            cursor++;
            continue;
        }

        // Measure the next word.
        int word_length = 0;
        while (cursor[word_length] != '\0' && cursor[word_length] != ' ' && cursor[word_length] != '\n')
        {
            word_length++;
        }

        // Place it, splitting words longer than a whole row.
        while (word_length > 0)
        {
            int chunk = word_length < max_chars ? word_length : max_chars;
            int needed = length + (length > 0 ? 1 : 0) + chunk;
            if (needed > max_chars)
            {
                if (row + 1 >= CONFIRM_DIALOG_MAX_LINES)
                {
                    truncated = true;
                    break;
                }
                row++;
                length = 0;
            }
            if (length > 0)
            {
                lines[row][length++] = ' ';
            }
            memcpy(&lines[row][length], cursor, (size_t)chunk);
            length += chunk;
            lines[row][length] = '\0';
            started = true;
            cursor += chunk;
            word_length -= chunk;
        }
    }

    if (truncated)
    {
        // Overwrite the tail of the last row with an ellipsis (or append it when the row is very short).
        int tail = (int)strlen(lines[row]);
        int keep = tail > max_chars - UI_ELLIPSIS_CHAR_COUNT ? max_chars - UI_ELLIPSIS_CHAR_COUNT : tail;
        if (keep < 0)
        {
            keep = 0;
        }
        for (int i = 0; i < UI_ELLIPSIS_CHAR_COUNT; i++)
        {
            lines[row][keep + i] = '.';
        }
        lines[row][keep + UI_ELLIPSIS_CHAR_COUNT] = '\0';
    }
    return started || truncated ? row + 1 : 0;
}

// Write `text` into a label's text buffer.
static void ConfirmDialog_SetLabelText(UIElement *label, const char *text)
{
    if (label)
    {
        snprintf(label->data.label.text.string, sizeof(label->data.label.text.string), "%s", text);
    }
}

// How many characters of the message font fit on one row of the sheet. A row of n glyphs measures
// cell + (n - 1) * advance (the same rule ui.c uses to hug text), and the sheet insets it by its padding on both
// sides plus the label's own padding.
static int ConfirmDialog_CharsPerRow(void)
{
    int max_chars = CONFIRM_LINE_BYTES - 1; // Never more than a Label can store.
    if (!s_lines[0])
    {
        return max_chars;
    }
    const Bitmap_Font *font = &s_lines[0]->data.label.font;
    int advance = BitmapFont_GetGlyphAdvance(font);
    int cell = BitmapFont_GetGlyphCellWidth(font);
    if (advance <= 0 || cell <= 0)
    {
        return max_chars;
    }
    float usable = UI_DIALOG_WIDTH_PX - 2.0f * ui_section_padding.x - 2.0f * s_lines[0]->padding.x;
    int fit = (int)floorf((usable - (float)cell) / (float)advance) + 1;
    if (fit < 1)
    {
        fit = 1;
    }
    return fit < max_chars ? fit : max_chars;
}

//----------------------------------------------------------------------------------
// Applying the request to the UI tree
//----------------------------------------------------------------------------------

// Push the stored request into the elements: title (upper case), wrapped message rows, button captions and
// the confirm button's role. Safe to call whenever the tree exists (also after a UI rebuild).
static void ConfirmDialog_ApplyContent(void)
{
    if (!s_host)
    {
        return;
    }

    // The title style folds to upper case only when the label is created, so fold the new text here too.
    char upper_title[CONFIRM_DIALOG_TITLE_MAX];
    for (size_t i = 0; i < sizeof(upper_title); i++)
    {
        upper_title[i] = (char)toupper((unsigned char)s_dialog.title[i]);
        if (s_dialog.title[i] == '\0')
        {
            break;
        }
    }
    ConfirmDialog_SetLabelText(s_title, upper_title);

    // Wrapped message rows; unused rows are disabled so they take no space in the hugged sheet.
    char lines[CONFIRM_DIALOG_MAX_LINES][CONFIRM_LINE_BYTES];
    int used = ConfirmDialog_WrapMessage(s_dialog.message, ConfirmDialog_CharsPerRow(), lines);
    for (int i = 0; i < CONFIRM_DIALOG_MAX_LINES; i++)
    {
        if (!s_lines[i])
        {
            continue;
        }
        ConfirmDialog_SetLabelText(s_lines[i], i < used ? lines[i] : "");
        SetEnabledState(s_lines[i], i < used);
    }

    // Buttons: captions plus roles (CANCEL is always INACTIVE; the caller picks ACTIVE or DANGER).
    PanelShared_SetButtonText(s_cancel_button, s_dialog.cancel_label);
    PanelShared_SetButtonText(s_confirm_button, s_dialog.confirm_label);
    UIElement_ApplyRoleColours(s_cancel_button, s_host->palette, UI_ROLE_INACTIVE);
    UIElement_ApplyRoleColours(s_confirm_button, s_host->palette, s_dialog.confirm_role);
}

// Lay the tree out, then centre the sheet in the root (the game viewport). "Centred" cannot be authored, so the
// offset is derived from the laid-out sheet size: lay out, measure, offset by half the free space, lay out again.
// Whole UI pixels keep the sheet's edges crisp.
static void ConfirmDialog_LayoutCentred(void)
{
    UpdateUISpace(s_host->root, s_host->seed_box);
    Vector2d free_space = {s_host->seed_box.dimensions.x - s_sheet->local_box.dimensions.x,
                           s_host->seed_box.dimensions.y - s_sheet->local_box.dimensions.y};
    Vector2d offset = {floorf(fmaxf(free_space.x, 0.0f) * 0.5f), floorf(fmaxf(free_space.y, 0.0f) * 0.5f)};
    s_sheet->authored_offset = (Offset){offset, OFFSET_FIXED};
    s_sheet->resolved_offset = (Offset){offset, OFFSET_FIXED};
    UpdateUISpace(s_host->root, s_host->seed_box);
}

//----------------------------------------------------------------------------------
// Closing
//----------------------------------------------------------------------------------

// Hide the dialog and hand control back to the normal input chain. Restores the window exit key that
// ConfirmDialog_Open suspended.
static void ConfirmDialog_Hide(void)
{
    s_dialog.open = false;
    if (s_host && s_host->root)
    {
        s_host->root->is_enabled = false;
    }
    SetExitKey(KEY_ESCAPE); // raylib's default exit key; Esc means "cancel" while the dialog is open.
    // A click on a dialog button gives that button UI focus. It is hidden now, and the Ctrl+S / Ctrl+O hotkeys only
    // run while nothing has focus, so drop it here rather than waiting for the next click.
    ClearUIFocus();
}

// Close the dialog and report the result. The request is copied to locals and the dialog fully closed BEFORE the
// callback runs, so the callback may open another dialog (which would reuse the state) or queue work.
static void ConfirmDialog_Resolve(bool confirmed)
{
    if (!s_dialog.open)
    {
        return;
    }
    ConfirmDialogResultFn callback = s_dialog.on_result;
    void *user_data = s_dialog.user_data;
    s_dialog.on_result = NULL;
    s_dialog.user_data = NULL;
    ConfirmDialog_Hide();
    if (callback)
    {
        callback(confirmed, user_data);
    }
}

// Confirm button click.
static void ConfirmDialog_OnConfirmClick(UIElement *button)
{
    (void)button;
    ConfirmDialog_Resolve(true);
}

// Cancel button click.
static void ConfirmDialog_OnCancelClick(UIElement *button)
{
    (void)button;
    ConfirmDialog_Resolve(false);
}

//----------------------------------------------------------------------------------
// Public API
//----------------------------------------------------------------------------------

// Open the dialog (see the header for the contract).
bool ConfirmDialog_Open(const ConfirmDialogDesc *desc)
{
    if (!desc || s_dialog.open || !s_host)
    {
        return false; // One dialog at a time; a missing tree means the markup failed to load.
    }

    ConfirmDialog_CopyText(s_dialog.title, sizeof s_dialog.title, desc->title, "Confirm");
    ConfirmDialog_CopyText(s_dialog.message, sizeof s_dialog.message, desc->message, "");
    ConfirmDialog_CopyText(s_dialog.confirm_label, sizeof s_dialog.confirm_label, desc->confirm_label, "OK");
    ConfirmDialog_CopyText(s_dialog.cancel_label, sizeof s_dialog.cancel_label, desc->cancel_label, "CANCEL");
    s_dialog.confirm_role = desc->confirm_role == UI_ROLE_DANGER ? UI_ROLE_DANGER : UI_ROLE_ACTIVE;
    s_dialog.on_result = desc->on_result;
    s_dialog.user_data = desc->user_data;
    s_dialog.open = true;

    // Drop anything that could still act on the world behind the dialog: the popup, text focus (the dialog
    // must own Enter / Esc), a UI drag capture and the hover reference.
    HidePopupMenu();
    ClearUIFocus();
    DragInteraction_ResetContext(DRAG_CONTEXT_UI);
    G_UIState.hovered_element = NULL;

    // Esc is the cancel key, so it must not also close the window (raylib's default exit key).
    SetExitKey(KEY_NULL);

    ConfirmDialog_ApplyContent();
    s_host->root->is_enabled = true;
    ConfirmDialog_LayoutCentred();
    return true;
}

// True while open.
bool ConfirmDialog_IsOpen(void)
{
    return s_dialog.open;
}

// Close as CANCEL.
void ConfirmDialog_Cancel(void)
{
    ConfirmDialog_Resolve(false);
}

// The dialog's root for hit-testing, or NULL when closed.
UIElement *ConfirmDialog_GetRoot(void)
{
    return (s_dialog.open && s_host) ? s_host->root : NULL;
}

// Modal input step: Enter confirms, Esc cancels, otherwise route the pointer through the normal UI dispatcher,
// which (restricted to this dialog by ResolveUIRootTarget) clicks the two buttons and ignores everything else.
InputRouteResult ConfirmDialog_Update(const InputFrame *input)
{
    if (!s_dialog.open || !input)
    {
        return INPUT_ROUTE_IGNORED;
    }

    if (IsKeyPressed(KEY_ESCAPE))
    {
        ConfirmDialog_Resolve(false);
        return INPUT_ROUTE_CAPTURED;
    }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
    {
        ConfirmDialog_Resolve(true);
        return INPUT_ROUTE_CAPTURED;
    }

    // Same drag-context bracket UpdateUISystem uses, so click detection (press then release) works.
    DragInteraction_BeginContextFrame(DRAG_CONTEXT_UI, input);
    ProcessUIInput(input, true);
    DragInteraction_EndContextFrame(DRAG_CONTEXT_UI, input);
    return INPUT_ROUTE_CAPTURED;
}

//----------------------------------------------------------------------------------
// Lifecycle
//----------------------------------------------------------------------------------

// Load confirm_dialog.xml, mount it on the game viewport, wire the buttons and, if a dialog was open when the UI
// was torn down (resize, scale or palette change), show it again.
void ConfirmDialog_Init(void)
{
    if (s_host)
    {
        return;
    }

    UIElement *root = UILoader_LoadFromFileWithResolvers(UI_COMPONENTS_DIR "/confirm_dialog.xml",
                                                         UIPalette_GetActive(),
                                                         ConfirmDialog_ResolveBinding,
                                                         ConfirmDialog_ResolveCommand,
                                                         NULL,
                                                         NULL);
    if (!root)
    {
        // XML is the single authoritative source; a load failure is an asset/build error.
        LOG_ERROR("ConfirmDialog_Init: failed to load confirm_dialog.xml; confirmations will not appear");
        return;
    }

    // Host on the game viewport (the dialog is centred in the world view); real root, markup re-parented under it.
    s_host = ViewHostSystem_Create(&game_viewport, 1.0f, ZERO_VECTOR_2D, UIPalette_GetActive(),
                                   confirm_dialog_root_spacing);
    if (!s_host)
    {
        DisposeUIElement(root);
        return;
    }
    ViewHostSystem_InitRoot(s_host);
    s_host->root->colour_fill = COLOURLESS_RGBA; // Transparent: only the sheet is visible.
    s_host->root->is_enabled = false;            // Hidden until ConfirmDialog_Open.
    AddElementToTree(root, s_host->root);

    // Re-acquire the elements by id (a miss is logged and left NULL; every user null-guards).
    s_sheet = PanelShared_Find(root, "ConfirmDialog", "confirm_sheet");
    s_title = PanelShared_Find(root, "ConfirmDialog", "confirm_title");
    s_cancel_button = PanelShared_Find(root, "ConfirmDialog", "confirm_cancel");
    s_confirm_button = PanelShared_Find(root, "ConfirmDialog", "confirm_ok");
    static const char *const line_ids[CONFIRM_DIALOG_MAX_LINES] = {"confirm_line_0", "confirm_line_1",
                                                                    "confirm_line_2", "confirm_line_3"};
    for (int i = 0; i < CONFIRM_DIALOG_MAX_LINES; i++)
    {
        s_lines[i] = PanelShared_Find(root, "ConfirmDialog", line_ids[i]);
    }
    if (!s_sheet || !s_cancel_button || !s_confirm_button)
    {
        LOG_ERROR("ConfirmDialog_Init: confirm_dialog.xml is missing required elements");
        ConfirmDialog_Dispose();
        return;
    }

    s_cancel_button->on_click = ConfirmDialog_OnCancelClick;
    s_confirm_button->on_click = ConfirmDialog_OnConfirmClick;
    // Nothing on the dialog is draggable: a drag started on the sheet must not move it.
    s_sheet->is_draggable = false;

    // Floating-sheet edge: the sheet sits over the bright world, so it takes the same 1 px panel-colour outline as
    // the popup's floating sheets (the PANEL surface fill).
    s_sheet->colour_border = UIPalette_GetSurfaceStyle(s_host->palette, UI_PALETTE_SURFACE_PANEL).fill;
    s_sheet->border_weight = UI_POPUP_EDGE_WEIGHT_PX;

    // A dialog that was open across a UI rebuild comes straight back.
    if (s_dialog.open)
    {
        ConfirmDialog_ApplyContent();
        s_host->root->is_enabled = true;
    }
    ConfirmDialog_LayoutCentred();
}

// Draw the dialog on top of every other panel while it is open.
void ConfirmDialog_Draw(void)
{
    if (!s_host || !s_dialog.open)
    {
        return;
    }
    // Re-centre every frame: the viewport (and so the free space) changes with the window and UI scale.
    ConfirmDialog_LayoutCentred();
    ViewHostSystem_Draw(s_host);
}

// Destroy the UI tree and clear every cached element. An open dialog's request is kept, so ConfirmDialog_Init can
// show it again after a UI rebuild.
void ConfirmDialog_Dispose(void)
{
    ViewHostSystem *host = s_host;
    s_host = NULL;
    ViewHostSystem_Destroy(host);
    s_sheet = NULL;
    s_title = NULL;
    s_cancel_button = NULL;
    s_confirm_button = NULL;
    for (int i = 0; i < CONFIRM_DIALOG_MAX_LINES; i++)
    {
        s_lines[i] = NULL;
    }
}
