# Confirmation Dialog

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

## Confirmation Dialog

`ConfirmDialog_Open` (`include/system/ui/confirm_dialog.h`, `src/engine/system/ui/confirm_dialog.c`, `src/engine/ui/components/confirm_dialog.xml`) is the shared modal "are you sure?" prompt. Style rules are in `UI_STYLE_GUIDE.md` ("Confirmation dialog").

**Contract.** One dialog at a time (opening while one is open returns `false`). Strings are copied, so temporaries are fine. The callback runs exactly once, after the dialog has closed, with `confirmed` true (confirm button or Enter) or false (cancel button, Esc or `ConfirmDialog_Cancel`). A click outside the sheet does nothing. The dialog survives a UI rebuild (resize, UI scale, palette).

**Input gate.** One central gate, in `UpdateInputSystem`: while `ConfirmDialog_IsOpen()` the route chain is skipped. `ConfirmDialog_Update` handles Enter, Esc and the two buttons, and `WorldSystem_TickSimulation` keeps the worlds running or paused as they were.

`ResolveUIRootTarget` returns only the dialog's tree while it is open, and `UpdateGameplayScreen` skips the debug hotkeys and the backtick render-style key (read outside the chain). Esc is also raylib's window exit key, so `ConfirmDialog_Open` suspends it (`SetExitKey(KEY_NULL)`) and closing restores it.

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

