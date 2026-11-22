/**********************************************************************************************
*
CONFIRM DIALOG MODULE
*
A small, generic, MODAL confirmation dialog shared by any feature that needs a "are you sure?"
step (first user: loading a quick save). A floating sheet centred in the game viewport shows a
title, a short message and two buttons: CANCEL (INACTIVE role) and a confirm button whose role
the caller picks (ACTIVE for a normal action, DANGER for a destructive one).

Behaviour
  * One dialog at a time. ConfirmDialog_Open returns false (and changes nothing) while a dialog is
    already open, so the caller can report "busy" or simply ignore the request.
  * Every string is copied into the dialog, so callers may pass temporaries.
  * The result callback runs EXACTLY ONCE, after the dialog has closed, so it may safely open
    another dialog or queue work.
  * Modal: while open, UpdateInputSystem hands the whole frame to ConfirmDialog_Update instead of
    running the UI / world input chain, so clicks, hover, drags, wheel and every hotkey are
    blocked from the world, toolbar, panels and popup. The simulation keeps ticking (running or
    paused, exactly as it was). Enter confirms, Esc cancels, clicking the buttons does the
    obvious thing, and clicking anywhere else does NOTHING (an accidental click must never
    dismiss or accept a destructive prompt).
  * The dialog survives a UI rebuild (window resize, UI scale or palette change): the state lives
    here, and ConfirmDialog_Init re-shows an open dialog.

Message length: Labels do not wrap, so the message is word-wrapped here into at most
CONFIRM_DIALOG_MAX_LINES lines of the sheet width (explicit '\n' also starts a new line). Text
beyond that is cut and ends in "...". Keep messages to about 100 characters.
*
**********************************************************************************************/
#ifndef CONFIRM_DIALOG_H
#define CONFIRM_DIALOG_H

#include <stdbool.h>
#include "input/drag_interaction.h" // InputRouteResult
#include "input/pointer_input.h"    // InputFrame
#include "system/ui_palette.h"      // UIColourRole
#include "ui/ui.h"                  // UIElement

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
#define CONFIRM_DIALOG_TITLE_MAX 32   // Bytes kept of the title, including the terminator.
#define CONFIRM_DIALOG_MESSAGE_MAX 192 // Bytes kept of the message, including the terminator.
#define CONFIRM_DIALOG_LABEL_MAX 16   // Bytes kept of each button label, including the terminator.
#define CONFIRM_DIALOG_MAX_LINES 4    // Wrapped message lines shown.

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

// Called once when the dialog closes: confirmed is true for the confirm button / Enter, false for the
// cancel button / Esc / ConfirmDialog_Cancel. Runs after the dialog is closed (it may open another).
typedef void (*ConfirmDialogResultFn)(bool confirmed, void *user_data);

// What to ask. Every string is copied; a NULL string uses the default shown in brackets.
typedef struct ConfirmDialogDesc
{
    const char *title;         // Heading, upper-cased by the title style ["Confirm"].
    const char *message;       // Body text, word-wrapped ["" = no body].
    const char *confirm_label; // Confirm button caption ["OK"].
    const char *cancel_label;  // Cancel button caption ["CANCEL"].
    UIColourRole confirm_role; // UI_ROLE_ACTIVE (normal) or UI_ROLE_DANGER (destructive); anything else reads as ACTIVE.
    ConfirmDialogResultFn on_result; // May be NULL (nothing to run).
    void *user_data;           // Passed back to on_result unchanged; the dialog never dereferences it.
} ConfirmDialogDesc;

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------

// Open the dialog. Returns false (and does nothing) when `desc` is NULL, another dialog is already open, or the
// dialog markup failed to load. Closes the popup menu, drops text focus and any UI drag first.
bool ConfirmDialog_Open(const ConfirmDialogDesc *desc);

// True while a dialog is open (the input gate in UpdateInputSystem and the debug hotkey gate read this).
bool ConfirmDialog_IsOpen(void);

// Close the dialog as if CANCEL was pressed: the callback runs once with confirmed = false. No-op when closed.
void ConfirmDialog_Cancel(void);

// Lifecycle, wired into InitUI / DrawUI / DestroyUI like the other panels.
void ConfirmDialog_Init(void);
void ConfirmDialog_Draw(void);
void ConfirmDialog_Dispose(void);

// Modal input step, called by UpdateInputSystem instead of the normal route chain while a dialog is open.
// Handles Enter / Esc and the dialog's buttons. Returns INPUT_ROUTE_CAPTURED while open, IGNORED when closed.
InputRouteResult ConfirmDialog_Update(const InputFrame *input);

// Root element of the open dialog for hit-testing (ResolveUIRootTarget restricts itself to it while modal), or
// NULL when closed.
UIElement *ConfirmDialog_GetRoot(void);

#endif
