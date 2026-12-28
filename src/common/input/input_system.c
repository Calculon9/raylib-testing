#include "input/input_system.h"

#include <stddef.h>

#include "editor/geometry_editor.h"
#include "editor/transform_gizmo.h"
#include "editor/undo.h" // Undo_BeginFrame
#include "system/player_system.h" // Play mode owns the frame while it is on
#include "system/systems.h"
#include "system/ui/confirm_dialog.h"
#include "system/ui_system.h"
#include "system/universe_system.h"

typedef InputRouteResult (*InputRouteHandler)(const InputFrame *input, InputRouteResult prior_result);

static InputRouteResult RouteUIInput(const InputFrame *input, InputRouteResult prior_result)
{
    (void)prior_result;
    return UpdateUISystem(input);
}

static InputRouteResult RouteGeometryEditorInput(const InputFrame *input, InputRouteResult prior_result)
{
    if (prior_result != INPUT_ROUTE_IGNORED)
    {
        return prior_result;
    }

    // With an entity selected the context world is its owning world, which the editor edits within.
    return UpdateGeometryEditor(UIState_GetContextWorld(), input);
}

// The transform tool's handles, after the geometry editor's (whose handles win where they meet) and before selection.
static InputRouteResult RouteTransformGizmoInput(const InputFrame *input, InputRouteResult prior_result)
{
    if (prior_result != INPUT_ROUTE_IGNORED)
    {
        return prior_result;
    }
    return TransformGizmo_Update(input);
}

static InputRouteResult RouteUniverseInput(const InputFrame *input, InputRouteResult prior_result)
{
    return UpdateUniverseSystem(input, prior_result);
}

static InputRouteResult RouteWorldInput(const InputFrame *input, InputRouteResult prior_result)
{
    return UpdateWorldSystem(input, prior_result);
}

// Play mode's chain (system/player_system.h): the same handler shape, run while a body is possessed instead of the editor's.
static const InputRouteHandler play_route_chain[] = {
    PlayerSystem_RouteSession,
    PlayerSystem_RouteLook,
    PlayerSystem_RouteWalk,
    PlayerSystem_RouteFire,
};
static const InputRouteHandler input_route_chain[] = {
    RouteUIInput,
    RouteGeometryEditorInput,
    RouteTransformGizmoInput,
    RouteUniverseInput,
    RouteWorldInput,
};

InputRouteResult UpdateInputSystem(const InputFrame *input)
{
    if (!input)
    {
        return INPUT_ROUTE_IGNORED;
    }

    // Undo's frame start comes first of all: a left press snapshots the scene before anything this frame can edit it.
    Undo_BeginFrame(input);

    // Modal gate (the single place that blocks input for a confirmation dialog): while one is open the whole route
    // chain is skipped, so nothing behind it (UI panels, tools, camera and hotkeys) sees the frame. Only the
    // dialog's own input runs, plus the simulation tick so the worlds keep running (or stay paused) as they were.
    if (ConfirmDialog_IsOpen())
    {
        InputRouteResult modal_result = ConfirmDialog_Update(input);
        WorldSystem_TickSimulation();
        return modal_result;
    }

    // Play mode gate (system/player_system.h): the player owns the frame. Its own route chain first (session, look, walk,
    // fire), then the simulation as usual (the world runs or stays paused as it was), then the camera on the body where
    // it has moved to. None of the editor's route chain runs, so no panel, tool, selection or editor hotkey sees the frame.
    if (PlayerSystem_IsActive())
    {
        InputRouteResult play_result = INPUT_ROUTE_IGNORED;
        for (size_t i = 0; i < ARRAY_COUNT(play_route_chain); i++)
        {
            play_result = play_route_chain[i](input, play_result);
        }
        WorldSystem_TickSimulation();
        PlayerSystem_PlaceCamera();
        return INPUT_ROUTE_HANDLED;
    }

    InputRouteResult result = INPUT_ROUTE_IGNORED;
    DragInteraction_BeginContextFrame(DRAG_CONTEXT_GAME, input);

    for (size_t i = 0; i < ARRAY_COUNT(input_route_chain); i++)
    {
        result = input_route_chain[i](input, result);
    }

    DragInteraction_EndContextFrame(DRAG_CONTEXT_GAME, input);
    return result;
}