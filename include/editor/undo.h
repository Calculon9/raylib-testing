/**********************************************************************************************
*
UNDO MODULE
*
Editor undo and redo (Ctrl+Z, Ctrl+Y or Ctrl+Shift+Z) by whole-scene snapshots. A step is the scene as it was just
before an edit, saved to memory with the scene writer (SceneIO_SaveToMemory) and restored with the scene loader
(SceneIO_LoadText), so every kind of edit (create, delete, move, reshape, components, cells, worlds) is covered by one
mechanism. The camera is kept as it is across a restore, and the selection is cleared (ids change on a load).
*
When a step is taken:
- At every left press a pending snapshot is taken first thing in the frame (Undo_BeginFrame), before any tool or
  drag captures anything, since a drag holds transient state (zeroed collision roles) that must never be saved.
- The first edit of that press gesture (press, hold and release) promotes the pending snapshot to an undo step; later
  edits of the same gesture add nothing, so a whole drag is one step.
- An edit with no gesture open (a key, a typed value committed with Enter) snapshots there and then. Edit sites call
  Undo_NoteEdit (or Undo_NoteUiAction) BEFORE they change anything.
- At most one step per frame. Edits made by the simulation itself (inside Undo_Suspend / Undo_Resume) take none.
*
Redo is kept only while the scene is as the last undo or redo left it: a certain edit (Undo_NoteEdit) drops it, and
after a UI action that may or may not have edited (Undo_NoteUiAction) the redo checks the scene still matches. An
undo restores the whole scene, so simulation progress since the step is undone too.
*
Requests are serviced at the scene service point (Undo_Service, after the command drain and before the worlds
update); they are refused while a mouse button is held or a drag is in progress.
*
**********************************************************************************************/
#ifndef UNDO_H
#define UNDO_H

#include <stdbool.h>

#include "input/pointer_input.h" // InputFrame

// Start of an input frame (before the route chain): counts the frame and opens, keeps or closes the press gesture,
// taking the pending snapshot on a left press.
void Undo_BeginFrame(const InputFrame *input);

// An edit of the scene is about to be made (call before changing anything): records an undo step as described above
// and drops the redo steps.
void Undo_NoteEdit(void);

// A UI action that may edit the scene is about to run (a button click, a field write): records a step like
// Undo_NoteEdit but keeps the redo steps, which the next redo checks against the scene instead.
void Undo_NoteUiAction(void);

// A gesture whose edits were all undone by hand (a cancelled drag, put back as it was): drop the step it recorded, so
// Ctrl+Z does not land on an identical scene. Nothing when the gesture recorded no step. The redo steps its first edit
// dropped stay dropped.
void Undo_CancelGesture(void);
// Nesting count of a stretch whose edits are the simulation's own (world updates, firing), not the user's.
void Undo_Suspend(void);
void Undo_Resume(void);

// Queue an undo or a redo for the next Undo_Service.
void Undo_RequestUndo(void);
void Undo_RequestRedo(void);

// Run a queued undo or redo. Called once per frame right after SceneIO_Service.
void Undo_Service(void);

// Free every step (shutdown).
void Undo_Shutdown(void);

#endif // UNDO_H
