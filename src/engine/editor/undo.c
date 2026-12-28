/**********************************************************************************************
*
UNDO MODULE (implementation)
*
**********************************************************************************************/
#include "editor/undo.h"

#include <stdio.h>
#include <string.h>

#include "common/common.h"               // LOG_ERROR
#include "input/drag_interaction.h"      // The game drag context (a capture in progress refuses a restore)
#include "persistence/scene_internal.h"  // SceneMemorySave, SceneIO_SaveToMemory, SceneIO_LoadText
#include "persistence/scene_io.h"        // SceneIO_SetStatus
#include "system/systems.h"              // WorldSystem_IsDragActive
#include "system/universe_system.h"      // UniverseSystem_GetCameraState / SetCameraState

// How many steps each stack keeps, and the most memory all the steps together may hold; past either the oldest undo
// steps are dropped first.
#define UNDO_MAX_STEPS 64
#define UNDO_MAX_BYTES ((size_t)256u * 1024u * 1024u)

// A stack of snapshots, oldest first (index count - 1 is the top).
typedef struct UndoStack
{
    SceneMemorySave steps[UNDO_MAX_STEPS];
    int count;
} UndoStack;

static UndoStack s_undo;
static UndoStack s_redo;

static SceneMemorySave s_pending;   // Taken at the gesture's press; promoted by its first edit
static bool s_gesture_open = false; // From a left press until the frame after its release
static bool s_gesture_recorded = false;
static bool s_gesture_released = false;
static bool s_left_down = false;

static unsigned int s_frame = 0;
// Frame of the last step taken. Frames count from 1, so edits made while frame 0 still holds (start-up: the default
// scene being built) match it and take no step.
static unsigned int s_recorded_frame = 0;
static int s_suspend = 0;

static bool s_undo_requested = false;
static bool s_redo_requested = false;

// Redo stays valid while the scene is as the last restore left it. A certain edit clears the redo stack at once; a UI
// action that may have edited sets `s_redo_check`, and the next redo compares the scene with `s_restored` first.
static bool s_redo_check = false;
static SceneMemorySave s_restored; // The text the last undo or redo loaded

// The bytes every stored step holds (for the memory cap).
static size_t Undo_StoredBytes(void)
{
    size_t total = 0;
    for (int i = 0; i < s_undo.count; i++)
    {
        total += s_undo.steps[i].capacity;
    }
    for (int i = 0; i < s_redo.count; i++)
    {
        total += s_redo.steps[i].capacity;
    }
    return total;
}

// Drop the oldest step of `stack` (its bottom), moving the rest down one place.
static void Undo_DropOldest(UndoStack *stack)
{
    if (stack->count <= 0)
    {
        return;
    }
    SceneIO_FreeMemorySave(&stack->steps[0]);
    memmove(&stack->steps[0], &stack->steps[1], sizeof stack->steps[0] * (size_t)(stack->count - 1));
    stack->count--;
    memset(&stack->steps[stack->count], 0, sizeof stack->steps[0]);
}

// Free every step of `stack`.
static void Undo_ClearStack(UndoStack *stack)
{
    for (int i = 0; i < stack->count; i++)
    {
        SceneIO_FreeMemorySave(&stack->steps[i]);
    }
    stack->count = 0;
}

// Whether two snapshots hold the same text (the writer is deterministic, so an unchanged scene saves identically).
static bool Undo_SameText(const SceneMemorySave *a, const SceneMemorySave *b)
{
    return a->text && b->text && a->length == b->length && memcmp(a->text, b->text, a->length) == 0;
}

// Push `save` onto `stack`, which takes ownership of its text. A snapshot identical to the top adds nothing (it is
// freed); a full stack, or the memory cap, drops the oldest undo steps first.
static void Undo_Push(UndoStack *stack, SceneMemorySave *save)
{
    if (stack->count > 0 && Undo_SameText(&stack->steps[stack->count - 1], save))
    {
        SceneIO_FreeMemorySave(save);
        return;
    }
    if (stack->count >= UNDO_MAX_STEPS)
    {
        Undo_DropOldest(stack);
    }
    while (s_undo.count > 0 && Undo_StoredBytes() + save->capacity > UNDO_MAX_BYTES)
    {
        Undo_DropOldest(&s_undo);
    }
    stack->steps[stack->count++] = *save;
    memset(save, 0, sizeof *save); // Ownership moved into the stack
}

// Pop the top of `stack` into `out` (ownership moves to the caller). False when the stack is empty.
static bool Undo_Pop(UndoStack *stack, SceneMemorySave *out)
{
    if (stack->count <= 0)
    {
        return false;
    }
    stack->count--;
    *out = stack->steps[stack->count];
    memset(&stack->steps[stack->count], 0, sizeof stack->steps[0]);
    return true;
}

// Show `text` in the status line (the info strip) and log it.
static void Undo_Report(const char *text)
{
    LOG_INFO("Undo: %s\n", text);
    SceneIO_SetStatus(text);
}

// Snapshot the live scene into `out`. False (with a log line) when the writer fails.
static bool Undo_Snapshot(SceneMemorySave *out)
{
    if (!SceneIO_SaveToMemory(out))
    {
        LOG_ERROR("Undo: snapshot failed: %s\n", out->error);
        return false;
    }
    return true;
}

void Undo_BeginFrame(const InputFrame *input)
{
    s_frame++;
    if (!input)
    {
        return;
    }
    s_left_down = input->left_down;

    if (input->left_pressed)
    {
        // A new gesture: snapshot the scene now, before anything in this frame's route chain can change it. A drag
        // still active from an earlier press (it should not be) would put transient state in the snapshot: skip then.
        SceneIO_FreeMemorySave(&s_pending);
        s_gesture_open = true;
        s_gesture_recorded = false;
        s_gesture_released = false;
        if (s_suspend == 0 && !WorldSystem_IsDragActive())
        {
            Undo_Snapshot(&s_pending);
        }
        return;
    }

    // The gesture stays open through its release frame (a button acts on the release), and closes on the next frame
    // with the button up: edits after that (keys, typed values) are steps of their own.
    if (s_gesture_open && s_gesture_released && !input->left_down)
    {
        s_gesture_open = false;
        SceneIO_FreeMemorySave(&s_pending);
    }
    else if (s_gesture_open && (input->left_released || !input->left_down))
    {
        s_gesture_released = true;
    }
}

// Record a step for an edit about to be made (see the header): the gesture's pending snapshot, or one taken now when no
// gesture is open. Nothing when a step was already taken this frame or this gesture.
static void Undo_Record(void)
{
    if (s_suspend > 0 || s_recorded_frame == s_frame)
    {
        return;
    }
    if (s_gesture_open)
    {
        if (s_gesture_recorded)
        {
            return;
        }
        s_gesture_recorded = true;
        if (s_pending.text)
        {
            Undo_Push(&s_undo, &s_pending);
        }
        else if (!WorldSystem_IsDragActive())
        {
            SceneMemorySave now = {0};
            if (Undo_Snapshot(&now))
            {
                Undo_Push(&s_undo, &now);
            }
        }
    }
    else
    {
        // No gesture: the scene is still as it was before this edit, unless a drag holds transient state.
        if (WorldSystem_IsDragActive())
        {
            return;
        }
        SceneMemorySave now = {0};
        if (Undo_Snapshot(&now))
        {
            Undo_Push(&s_undo, &now);
        }
    }
    s_recorded_frame = s_frame;
    LOG_INFO("Undo: step recorded (%d held)\n", s_undo.count);
}

void Undo_NoteEdit(void)
{
    if (s_suspend > 0)
    {
        return;
    }
    Undo_Record();
    // A certain edit makes the redo steps unreachable.
    Undo_ClearStack(&s_redo);
    s_redo_check = false;
    SceneIO_FreeMemorySave(&s_restored);
}

void Undo_NoteUiAction(void)
{
    if (s_suspend > 0)
    {
        return;
    }
    Undo_Record();
    if (s_redo.count > 0)
    {
        s_redo_check = true; // It may not have edited anything: the next redo looks
    }
}

void Undo_CancelGesture(void)
{
    SceneMemorySave dropped = {0};
    if (s_suspend > 0 || !s_gesture_open || !s_gesture_recorded || !Undo_Pop(&s_undo, &dropped))
    {
        return;
    }
    SceneIO_FreeMemorySave(&dropped);
    s_gesture_recorded = false; // A further edit in this gesture takes a step again
    s_recorded_frame = 0;
}
void Undo_Suspend(void)
{
    s_suspend++;
}

void Undo_Resume(void)
{
    if (s_suspend > 0)
    {
        s_suspend--;
    }
}

void Undo_RequestUndo(void)
{
    s_undo_requested = true;
    s_redo_requested = false;
}

void Undo_RequestRedo(void)
{
    s_redo_requested = true;
    s_undo_requested = false;
}

// Load `step` (the camera kept as it is) and remember its text as the restored scene. False (the scene untouched or
// rolled back by the loader) when the load fails; `step` is freed either way unless kept as s_restored.
static bool Undo_Restore(SceneMemorySave *step)
{
    Camera2d camera = {0};
    UniverseSystem_GetCameraState(&camera);
    Undo_Suspend(); // The load's own work is not an edit
    SceneIOResult result = SceneIO_LoadText(step->text, true);
    Undo_Resume();
    if (!result.ok)
    {
        LOG_ERROR("Undo: restore failed: %s\n", result.message);
        SceneIO_FreeMemorySave(step);
        return false;
    }
    UniverseSystem_SetCameraState(&camera);
    SceneIO_FreeMemorySave(&s_restored);
    s_restored = *step;
    memset(step, 0, sizeof *step);
    s_redo_check = false;
    return true;
}

// Move one step from `from` to the scene, pushing the current scene onto `to` (undo: from undo to redo; redo: the other
// way). Steps identical to the current scene (no-op steps, such as a click that changed nothing) are skipped first.
static void Undo_Step(UndoStack *from, UndoStack *to, const char *verb)
{
    SceneMemorySave current = {0};
    if (!Undo_Snapshot(&current))
    {
        Undo_Report(verb[0] == 'u' ? "Undo failed: the scene could not be saved"
                                         : "Redo failed: the scene could not be saved");
        return;
    }
    while (from->count > 0 && Undo_SameText(&from->steps[from->count - 1], &current))
    {
        SceneMemorySave dropped = {0};
        Undo_Pop(from, &dropped);
        SceneIO_FreeMemorySave(&dropped);
    }
    SceneMemorySave step = {0};
    if (!Undo_Pop(from, &step))
    {
        SceneIO_FreeMemorySave(&current);
        char text[48];
        snprintf(text, sizeof text, "Nothing to %s", verb);
        Undo_Report(text);
        return;
    }

    SceneMemorySave kept = current; // Pushed only once the restore has worked
    if (!Undo_Restore(&step))
    {
        SceneIO_FreeMemorySave(&kept);
        char text[64];
        snprintf(text, sizeof text, "%s failed: the step could not be loaded", verb[0] == 'u' ? "Undo" : "Redo");
        Undo_Report(text);
        return;
    }
    Undo_Push(to, &kept);

    // The restore replaced the scene: an open gesture's pending snapshot is of the old one.
    SceneIO_FreeMemorySave(&s_pending);
    s_gesture_recorded = true;

    char text[64];
    snprintf(text, sizeof text, "%s (%d left)", verb[0] == 'u' ? "Undone" : "Redone", from->count);
    Undo_Report(text);
}

void Undo_Service(void)
{
    if (!s_undo_requested && !s_redo_requested)
    {
        return;
    }
    const bool undo = s_undo_requested;
    s_undo_requested = false;
    s_redo_requested = false;

    // A held button or a drag in progress holds transient state the load would tear out from under it.
    if (s_left_down || WorldSystem_IsDragActive() || DragInteraction_GetContext(DRAG_CONTEXT_GAME)->has_capture)
    {
        Undo_Report("Release the mouse first");
        return;
    }

    if (undo)
    {
        Undo_Step(&s_undo, &s_redo, "undo");
        return;
    }

    // Redo: valid only while the scene is as the last restore left it.
    if (s_redo.count > 0 && s_redo_check)
    {
        SceneMemorySave current = {0};
        bool unchanged = s_restored.text && Undo_Snapshot(&current) && Undo_SameText(&current, &s_restored);
        SceneIO_FreeMemorySave(&current);
        if (!unchanged)
        {
            Undo_ClearStack(&s_redo);
        }
        s_redo_check = false;
    }
    Undo_Step(&s_redo, &s_undo, "redo");
}

void Undo_Shutdown(void)
{
    Undo_ClearStack(&s_undo);
    Undo_ClearStack(&s_redo);
    SceneIO_FreeMemorySave(&s_pending);
    SceneIO_FreeMemorySave(&s_restored);
    s_gesture_open = false;
    s_redo_check = false;
}
