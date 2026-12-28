/**********************************************************************************************
 *
 *   raylib - Advance Game template
 *
 **********************************************************************************************/
#include "raylib.h"
#include <math.h>   // fminf / roundf (slider values)
#include <stdint.h>
#include "math/cvectors2d.h"
#include "camera/camera.h"
#include "ui/binding.h" // Binding_ReadSource / Binding_WriteSink (slider values)
#include "ui/ui_input.h"
#include "editor/undo.h" // Undo_NoteUiAction (clicks and slider writes may edit the scene)
#include "system/ui_system.h"
#include "system/ui/utility_panel_system.h"
#include "system/ui/visual_panel_system.h"
#include "system/ui/dropdown.h"
#include "system/ui/tool_options.h"
#include "system/ui/state_manager_system.h"
#include "system/viewport_system.h"
#include "system/utility_system.h"
#include "system/clipboard.h" // Clipboard_GetText / Clipboard_SetText (text field copy, cut and paste)
#include <stdlib.h>
#include "world/world.h"
#include "system/ui/world_manager_system.h"
#include "system/ui/popup_menu.h"
#include "system/ui/confirm_dialog.h"
#include "system/ui/toolbar_system.h"
#include "world/universe.h"
#include "system/command_system.h"
#include "input/drag_interaction.h"

//----------------------------------------------------------------------------------
// Module Variables Definition (local)
//----------------------------------------------------------------------------------
Text_64_IOState tbox_io_buffers = {0};
// Scroll distance per mouse-wheel notch, in UI pixels.
#define UI_SCROLL_STEP_PX 38.0f
//----------------------------------------------------------------------------------
// Functions Definition
//----------------------------------------------------------------------------------
void HandleMouseEvents(UIElement *root_element, const InputFrame *input);
void HandleLeftMouseDown(UIElement *element, Vector2d mouse_coords);
void HandleLeftMouseUp(UIElement *target, Vector2d mouse_coords);
void HandleTextBoxClick(UIElement *clicked);
void HandleBtnClick(UIElement *target);
void HandleHoverItem(UIElement *target);
void HandleUIDragging(UIElement *e, Vector2d mouse_coords);
//void HandleFocusSwitch(UIElement *curr_focus, UIElement *prev_focus);
void HandleTextCommit(UIElement *element, Text_64_IOState *tbox_buffers);
// Vector2d CalculateDragOffset(UIElement *target, Vector2d mouse_coords);
void UpdateTextIO(void);
void RevertTextChanges(UIElement *tbox, Text_64_IOState *t_bufs);
// bool IsMouseDragged(MouseDownState mouse_down_state);
// bool IsMouseClicked(MouseDownState mouse_down_state);
void InitTextBuffers(UIElement *e, Text_64_IOState *t_bufs);
UIElement *ResolveUIRootTarget(Vector2d mouse_coords);
Vector2d ResolvePixelToLocalDragScale(UIElement *element);
bool ResolvePointerLocalCoords(UIElement *element, Vector2d mouse_pixel_coords, Vector2d *out_local_coords);
void UpdateUIFocus(UIElement *element);
void UpdateDragFocus(UIElement *element, Vector2d mouse_coords);
void ClearUIFocus(void);
// void ResetDragState(void);

static DragInteractionState *GetUIDragContext(void)
{
    return DragInteraction_GetContext(DRAG_CONTEXT_UI);
}

// Find the nearest scrollable ancestor under the pointer.
static UIElement *FindScrollableAncestor(UIElement *target)
{
    for (UIElement *element = target; element; element = element->parent)
    {
        if (element->is_scrollable_y || element->is_scrollable_x)
        {
            return element;
        }
    }

    return NULL;
}

// ---- Slider fields (UISlider) ----------------------------------------------------------------
// A press on a slider (without Ctrl, and not on the slider being typed into) does not focus it for typing: a drag
// scrubs its value and a plain click toggles it (or, for a slider that does not toggle, opens it for typing). The
// slider pressed this time, and its value when the press began (a drag moves the value relative to it).
static UIElement *s_slider_pressed = NULL;
static float s_slider_start = 0.0f;

// The slider's current value through its binding. False when it has none to read.
static bool Slider_ReadValue(const UIElement *e, float *out)
{
    const Binding *binding = e->data.textbox.binding;
    if (!binding)
    {
        return false;
    }
    BindingValue value = Binding_ReadSource(&binding->source);
    if (value.type == BIND_FLOAT)
    {
        *out = value.as.f;
        return true;
    }
    if (value.type == BIND_INT)
    {
        *out = (float)value.as.i;
        return true;
    }
    return false;
}

// Write `value` (kept within the slider's range, snapped when whole) through the slider's binding.
static void Slider_WriteValue(const UIElement *e, float value)
{
    const UISlider *slider = &e->data.textbox.slider;
    const Binding *binding = e->data.textbox.binding;
    if (!binding)
    {
        return;
    }
    value = fminf(fmaxf(value, slider->minimum), slider->maximum);
    if (slider->whole)
    {
        value = roundf(value);
    }
    BindingValue out = (binding->source.value_type == BIND_INT) ? (BindingValue){.type = BIND_INT, .as.i = (int)value}
                                                                : (BindingValue){.type = BIND_FLOAT, .as.f = value};
    Undo_NoteUiAction(); // A slider may drive scene data: an undo step before the write
    Binding_WriteSink(&binding->sink, out);
}

// Scrub the pressed slider: the full width of the box is the whole range (a tenth of it with Shift held, for fine
// steps), measured from where the press began, so the value never jumps on the first move.
static void Slider_Drag(UIElement *e)
{
    const UISlider *slider = &e->data.textbox.slider;
    DragInteractionState *drag_ctx = GetUIDragContext();
    float width = e->screen_box.dimensions.x; // Screen pixels, like the pointer
    if (width < 1.0f)
    {
        return;
    }
    float travel = drag_ctx->pointer_state.current_pos.x - drag_ctx->pointer_state.initial_pos.x;
    float fine = (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)) ? 0.1f : 1.0f;
    Slider_WriteValue(e, s_slider_start + ((travel / width) * (slider->maximum - slider->minimum) * fine));
}

// A plain click on a toggle slider: an "on" value (anything but neutral) is remembered and the slider set to neutral;
// a neutral one goes back to the remembered value, or to its starting value when nothing is remembered.
static void Slider_Toggle(UIElement *e)
{
    UISlider *slider = &e->data.textbox.slider;
    float value = 0.0f;
    if (!Slider_ReadValue(e, &value))
    {
        return;
    }
    if (value != slider->neutral)
    {
        slider->remembered = value;
        slider->has_remembered = true;
        Slider_WriteValue(e, slider->neutral);
    }
    else
    {
        Slider_WriteValue(e, slider->has_remembered ? slider->remembered : slider->on_value);
    }
}

// Ctrl+wheel over a slider (not one open for typing) nudges its value one step per notch: 1 on a whole-number slider,
// a hundredth of the range otherwise, a tenth of the range with Shift held too. Only the wheel's direction is used,
// so a trackpad's small fractional deltas still step cleanly. True when the wheel was used here.
static bool Slider_Nudge(UIElement *e, float wheel_delta)
{
    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    float value = 0.0f;
    if (!ctrl || !UIElement_IsSlider(e) || e == G_UIState.focused_element || !Slider_ReadValue(e, &value))
    {
        return false;
    }
    const UISlider *slider = &e->data.textbox.slider;
    float range = slider->maximum - slider->minimum;
    bool coarse = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    float step = coarse ? (range * 0.1f) : (slider->whole ? 1.0f : (range * 0.01f));
    Slider_WriteValue(e, value + ((wheel_delta > 0.0f) ? step : -step));
    return true;
}

// The last toggle slider clicked and when (seconds), so a second click on it soon after reads as a double-click.
#define SLIDER_DOUBLE_CLICK_SECONDS 0.3
static UIElement *s_slider_last_click = NULL;
static double s_slider_last_click_time = 0.0;

// Find the nearest element at or above `target` that carries an on_scroll handler.
static UIElement *FindScrollHandler(UIElement *target)
{
    for (UIElement *element = target; element; element = element->parent)
    {
        if (element->on_scroll)
        {
            return element;
        }
    }

    return NULL;
}

static void ResetTextBuffers(Text_64_IOState *tbox_buffers)
{
    if (!tbox_buffers)
    {
        return;
    }

    tbox_buffers->has_pending_edit = false;
    tbox_buffers->temp_buffer.string[0] = '\0';
}

static void SnapshotTextBuffers(Text_64_IOState *tbox_buffers, const char *text)
{
    if (!tbox_buffers || !text)
    {
        return;
    }

    safe_strncpy(tbox_buffers->temp_buffer.string, text, MAX_TEXTBOX_CHARS);
    tbox_buffers->has_pending_edit = false;
}

static bool HasPendingTextEdit(const Text_64_IOState *tbox_buffers)
{
    return tbox_buffers && tbox_buffers->has_pending_edit;
}

static void ClearTextFocus(Text_64_IOState *tbox_buffers)
{
    ResetTextBuffers(tbox_buffers);
    ClearUIFocus();
}

static UIElement *FindOwningRoot(UIElement *element)
{
    UIElement *current = element;
    while (current)
    {
        if (current->type == UI_ELEMENT_ROOT)
        {
            return current;
        }
        current = current->parent;
    }

    return NULL;
}

Vector2d ResolvePixelToLocalDragScale(UIElement *element)
{
    UIElement *root = FindOwningRoot(element);
    if (!root)
    {
        return (Vector2d){1.0f, 1.0f};
    }

    Vector2d local_size = {(float)root->data.root.space.columns, (float)root->data.root.space.rows};
    Vector2d pixel_size = root->screen_box.dimensions;

    Vector2d scale = {1.0f, 1.0f};
    if (local_size.x > 0.0f && pixel_size.x > 0.0f)
    {
        scale.x = local_size.x / pixel_size.x;
    }
    if (local_size.y > 0.0f && pixel_size.y > 0.0f)
    {
        scale.y = local_size.y / pixel_size.y;
    }

    if (frame_counter.total_frames % 1800 == 0)
        LOG_INFO("Drag scale for element [%s]: (%.2f, %.2f)", GetElementTypeName(element->type), scale.x, scale.y);

    return scale;
}

bool ResolvePointerLocalCoords(UIElement *element, Vector2d mouse_pixel_coords, Vector2d *out_local_coords)
{
    if (!element || !out_local_coords)
    {
        return false;
    }

    UIElement *root = FindOwningRoot(element);
    if (!root)
    {
        return false;
    }

    Vector2d pixels_to_local_scale = ResolvePixelToLocalDragScale(root);
    Vector2d root_pixel_origin = root->screen_box.coords;
    Vector2d pixel_delta = VectorDiff_2d(mouse_pixel_coords, root_pixel_origin);

    // Panel-local UI pixels measured from the root's top-left (the root's viewport origin is in a
    // different unit, so it is not added).
    out_local_coords->x = pixel_delta.x * pixels_to_local_scale.x;
    out_local_coords->y = pixel_delta.y * pixels_to_local_scale.y;
    return true;
}
// DISPATCHER - UI activities
void ProcessUIInput(const InputFrame *input, bool cursor_in_region)
{
    // Forget last frame's hover first, so an early return (no input / pointer outside the UI)
    // can never leave a stale element pointer behind for the hover hints to read.
    G_UIState.hovered_element = NULL;

    if (!input)
    {
        return;
    }

    Vector2d mouse_coords = input->pointer_position;
    if (!cursor_in_region)
    {
        DragInteractionState *drag_ctx = GetUIDragContext();
        if ((input->left_down && drag_ctx->has_capture) ||
            (input->left_released && drag_ctx->pointer_state.left_button_hold_ticks > 0))
        {
            HandleMouseEvents(NULL, input);
        }
        return;
    }

    // If focus was disabled externally, clear it so stale input cannot flow through.
    if (G_UIState.focused_element && !G_UIState.focused_element->is_enabled)
    {
        RevertTextChanges(G_UIState.focused_element, &tbox_io_buffers);
        ClearTextFocus(&tbox_io_buffers);
    }

    UIElement *target = ResolveUIRootTarget(mouse_coords);
    if (target && !target->is_enabled)
    {
        target = NULL;
    }

    // Publish the hovered element for read-only consumers (detail strip hover hints).
    G_UIState.hovered_element = target;

    if (input->wheel_delta != 0.0f)
    {
        // An element-level wheel handler (e.g. a toolbar tool button that cycles its
        // selection) takes precedence over panel scrolling. Only when no ancestor of the
        // hovered element carries one do we fall through to the scrollable-ancestor path,
        // so existing scroll panels keep working unchanged.
        // Ctrl+wheel over a slider nudges its value first, so the panel under it does not scroll.
        UIElement *scroll_target = FindScrollHandler(target);
        if (Slider_Nudge(target, input->wheel_delta))
        {
            // Nudged: the wheel is used up
        }
        else if (scroll_target)
        {
            scroll_target->on_scroll(scroll_target, input->wheel_delta);
        }
        else
        {
            UIElement *scrollable = FindScrollableAncestor(target);
            if (scrollable)
            {
                if (scrollable->is_scrollable_x && !scrollable->is_scrollable_y)
                {
                    ScrollUIElementX(scrollable, -input->wheel_delta * UI_SCROLL_STEP_PX);
                }
                else
                {
                    ScrollUIElementY(scrollable, -input->wheel_delta * UI_SCROLL_STEP_PX);
                }
            }
        }
    }

    HandleHoverItem(target);
    HandleMouseEvents(target, input);
    UpdateTextIO();
}

void HandleMouseEvents(UIElement *target, const InputFrame *input)
{
    if (!input)
    {
        return;
    }

    Vector2d mouse_coords = input->pointer_position;
    // -----HANDLE LEFT MOUSE-----
    // Phase A: Handle the Start/New Events
    // Update the shared UI drag context.
    if (input->left_down)
    {
        // Handle it
        HandleLeftMouseDown(target, mouse_coords);
    }
    else if (input->left_released)
    {
        HandleLeftMouseUp(target, mouse_coords);
    }

    // -----HANDLE RIGHT MOUSE-----
    // A right press on an enabled element with a handler fires it at once (no drag or hold to tell apart, and no undo
    // step: it opens a card, it does not edit the scene).
    if (input->right_pressed && target && target->is_enabled && target->on_right_click != NULL)
    {
        target->on_right_click(target);
    }
}

// HANDLER - MOUSE DOWN
void HandleLeftMouseDown(UIElement *target, Vector2d mouse_coords)
{
    DragInteractionState *drag_ctx = GetUIDragContext();

    if (target && !target->is_enabled)
    {
        target = NULL;
    }

    // EVENT PHASE: Check if focus shifted (Only runs on the *initial* press frame)
    if (drag_ctx->pointer_state.left_button_hold_ticks == 1)
    {
        // A slider pressed without Ctrl (and not already open for typing) is scrubbed or toggled, not focused: the
        // focus moves to nothing, so no text editing starts. Ctrl+press focuses it for typing as an ordinary field.
        bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
        s_slider_pressed = (UIElement_IsSlider(target) && target != G_UIState.focused_element && !ctrl) ? target : NULL;
        if (s_slider_pressed && !Slider_ReadValue(s_slider_pressed, &s_slider_start))
        {
            s_slider_pressed = NULL; // Nothing to scrub (no value bound): behave as a field
        }
        UIElement *focus_target = s_slider_pressed ? NULL : target;

        if (focus_target != G_UIState.focused_element)
        {
            // Commit pending textbox edits when focus changes; if commit fails,
            // HandleTextCommit reverts using the snapshot buffer.
            if (G_UIState.focused_element && IsEditableTextbox(G_UIState.focused_element) && HasPendingTextEdit(&tbox_io_buffers))
            {
                HandleTextCommit(G_UIState.focused_element, &tbox_io_buffers);
            }
            else
            {
                RevertTextChanges(G_UIState.focused_element, &tbox_io_buffers);
            }

            // Initialise new focus and new state
            UpdateUIFocus(focus_target);
            InitTextBuffers(focus_target, &tbox_io_buffers);
            // Do NOT return here anymore; let the code cascade into starting the drag!
        }

        // EVENT PHASE: Initialize Dragging if applicable
        if (target && !drag_ctx->has_capture) // && target->is_draggable ) //Assume everything is draggable for now
        {
            UpdateDragFocus(target, mouse_coords);
        }
    }

    // STATE PHASE: Process Ongoing Drag (Runs every frame the mouse is held down, including frame 1)
    if (drag_ctx->has_capture && drag_ctx->target_kind == DRAG_TARGET_UI_ELEMENT)
    {
        // Use threshold check to see if the user has dragged past the deadzone (the pointer latches it: once a drag, a
        // drag until release, even back inside the dead zone)
        if (DragInteraction_IsDragActive(drag_ctx, INPUT_DRAG_THRESHOLD_PIXELS))
        {
            UIElement *dragged_element = (UIElement *)drag_ctx->target;
            if (dragged_element && dragged_element == s_slider_pressed)
            {
                Slider_Drag(dragged_element); // Scrub the slider's value
            }
            else if (dragged_element && dragged_element->is_draggable)
            {
                // CRITICAL: Always drag the lock-on target, NOT the element currently under the hover cursor!
                HandleUIDragging(dragged_element, mouse_coords);
            }
        }
    }

    // Debug logging
    if (frame_counter.total_frames % 180 == 0)
    {
        Vector2d drag_delta = DragInteraction_GetPointerDelta(drag_ctx);
        LOG_INFO("MOUSE DOWN [%s] | DRAG_DELTA (%0.0f,%0.0f)\n", GetElementTypeName(target ? target->type : UI_ELEMENT_NONE), drag_delta.x, drag_delta.y);
    }
}

// HANDLER - MOUSE DOWN
void HandleLeftMouseUp(UIElement *target, Vector2d mouse_coords)
{
    DragInteractionState *drag_ctx = GetUIDragContext();

    if (target && !target->is_enabled)
    {
        target = NULL;
    }

    // -----CHECK IF IT WAS A CLICK (e.g. MOUSE DOWN FOR <20 frames)-----
    if (drag_ctx->pointer_state.left_button_hold_ticks > 0) // Only need to do something if the mouse was down, i.e. there was either a drag, or click
    {
        if (DragInteraction_IsClick(drag_ctx, INPUT_CLICK_MAX_HOLD_TICKS, INPUT_DRAG_THRESHOLD_PIXELS))
        {
            Vector2d local_coords = ZERO_VECTOR_2D;
            bool has_local_coords = ResolvePointerLocalCoords(target, mouse_coords, &local_coords);

            if (has_local_coords)
            {
                LOG_INFO("CLICKED [%s] | PIXEL (%.0f, %.0f) | LOCAL (%.2f, %.2f)\n", GetElementTypeName(target ? target->type : UI_ELEMENT_NONE), mouse_coords.x, mouse_coords.y, local_coords.x, local_coords.y);
            }
            else
            {
                LOG_INFO("CLICKED [%s] | PIXEL (%.0f, %.0f)\n", GetElementTypeName(target ? target->type : UI_ELEMENT_NONE), mouse_coords.x, mouse_coords.y);
            }

            // Handle Interaction
            if (target && target == s_slider_pressed)
            {
                // A toggle slider toggles at once on a click; a second click on it soon after (a double-click) toggles
                // it back, undoing the first, and opens it for typing like every other slider.
                double now = GetTime();
                bool double_click = (target == s_slider_last_click) &&
                                    ((now - s_slider_last_click_time) < SLIDER_DOUBLE_CLICK_SECONDS);
                if (target->data.textbox.slider.toggle && !double_click)
                {
                    Slider_Toggle(target);
                    s_slider_last_click = target;
                    s_slider_last_click_time = now;
                }
                else
                {
                    // A slider that does not toggle opens for typing on a click (the focus was held back at the press);
                    // a toggle slider does so on its double-click, after its first click's toggle is undone.
                    if (double_click)
                    {
                        Slider_Toggle(target);
                        s_slider_last_click = NULL;
                    }
                    HandleTextBoxClick(target);
                    UpdateUIFocus(target);
                    InitTextBuffers(target, &tbox_io_buffers);
                }
            }
            else if (target && IsTextbox(target))
            {
                HandleTextBoxClick(target);
            }
            else if (target && target->on_click != NULL)
            {
                HandleBtnClick(target);
            }
        }

        LOG_INFO("ENDED MOUSE DOWN [%s]\n", GetElementTypeName(target ? target->type : UI_ELEMENT_NONE));
    }
    s_slider_pressed = NULL; // The press is over (clicked, scrubbed or released elsewhere)
}

// Fire a clicked element's handler. Any enabled element with a non-NULL base
// on_click is dispatchable now that interaction is not tied to element type.
void HandleBtnClick(UIElement *target)
{
    if (!UIElement_IsEnabled(target) || target->on_click == NULL)
    {
        return;
    }

    // Any button may edit the scene (panel actions, chips): an undo step before its handler runs. One that changes
    // nothing leaves a step identical to the scene, which undo skips.
    Undo_NoteUiAction();
    target->on_click(target);
}

// Fire the hovered element's base on_hover. Any enabled element with a non-NULL
// handler hovers now; there is NO built-in tint - a handler that wants a visual
// change sets element->colour_fill itself (decision 1b).
void HandleHoverItem(UIElement *target)
{
    if (target && target->is_enabled && target->on_hover != NULL)
    {
        target->on_hover(target);
    }
}

// Dispatch a submit button's action, reading the action code from the base
// interaction_user_data pointer attached by the state manager.
void HandleBtnSubmitClick(UIElement *btn)
{
    int action = BUTTON_ACTION_NONE;
    if (btn->interaction_user_data)
        action = *(int *)(btn->interaction_user_data);

    if (action == BUTTON_ACTION_CREATE_ENTITY)
    {
        // Enqueue a create-entity command instead of creating immediately
        if (G_UIState.entity_create_params)
        {
            EnqueueCreateBody2d(G_UIState.entity_create_params);
        }
    } else if (action == BUTTON_ACTION_DELETE_ENTITY)
    {
        // Enqueue a delete-entity command instead of deleting immediately
        EntityId selected_entity_id = UIState_GetSelectedEntityId();
        if (selected_entity_id != INVALID_ENTITY_ID)
        {
            EnqueueDeleteEntity(selected_entity_id);
        }
    }
    else if (action == BUTTON_ACTION_CREATE_WORLD)
    {
        EnqueueCreateWorld();
    }
}

void HandleUIDragging(UIElement *e, Vector2d mouse_coords)
{
    if (!e || !e->is_enabled)
        return;

    // Convert screen-pixel drag delta into UI logical units using the dragged
    // element's owning root, so drag math is panel-agnostic.
    Vector2d pixels_to_ui_local_scale = ResolvePixelToLocalDragScale(e);

    // Calculate the raw mouse travel distance since the click frame
    DragInteractionState *drag_ctx = GetUIDragContext();
    Vector2d mouse_down_origin = drag_ctx->pointer_state.initial_pos;
    Vector2d total_pixel_travel = VectorDiff_2d(drag_ctx->pointer_state.current_pos, mouse_down_origin);

    // Convert total pixel travel into total virtual unit travel
    Vector2d total_local_travel = (Vector2d){total_pixel_travel.x * pixels_to_ui_local_scale.x, total_pixel_travel.y * pixels_to_ui_local_scale.y};

    // Absolute Target Calculation
    Vector2d new_local_offset;
    new_local_offset.x = drag_ctx->target_anchor.x + total_local_travel.x;
    new_local_offset.y = drag_ctx->target_anchor.y + total_local_travel.y;

    // Compute real pixel offsets for accurate telemetry tracking
    Vector2d new_pixel_offset = (Vector2d){new_local_offset.x / pixels_to_ui_local_scale.x, new_local_offset.y / pixels_to_ui_local_scale.y};
    Vector2d diff_local = VectorDiff_2d(new_local_offset, e->authored_offset.offset);
    Vector2d diff_pixel = (Vector2d){diff_local.x / pixels_to_ui_local_scale.x, diff_local.y / pixels_to_ui_local_scale.y};

    // Finalise properties assignment
    if (e->parent && e->resolved_offset.offset_mode == OFFSET_PERCENT)
    {
        e->resolved_offset.offset_mode = OFFSET_FIXED;
        e->authored_offset.offset_mode = OFFSET_FIXED;
    }

    e->resolved_offset.offset = new_local_offset;
    e->authored_offset.offset = new_local_offset;
    e->is_dirty = true;

    // Clean debug logging throttling
    if ((diff_pixel.x > 0 || diff_pixel.y > 0) && frame_counter.total_frames % 120 == 0) // (frame_counter.total_frames % 180 == 0)
    {
        LOG_INFO("DRAGGED [%s] | DIFF (%0.2f, %0.2f)(%0.0f, %0.0f) | NewOffset (%0.2f, %0.2f)(%0.0f, %0.0f)\n", GetElementTypeName(e->type), diff_local.x, diff_local.y, diff_pixel.x, diff_pixel.y, new_local_offset.x, new_local_offset.y, new_pixel_offset.x, new_pixel_offset.y);
    }
}

// The issue is that when changing focus from a tbox to anything else, if no text is input then no pre-existing txt is written to temp buffer. Then in here, we write "nothing" back to it!!
void RevertTextChanges(UIElement *e, Text_64_IOState *tbox_buffers)
{
    if (!IsTextbox(e))
    {
        return;
    }
    safe_strncpy(e->data.textbox.text.string, tbox_buffers->temp_buffer.string, MAX_TEXTBOX_CHARS);

    // Reset tracking buffers
    ResetTextBuffers(tbox_buffers);
}

void HandleTextCommit(UIElement *element, Text_64_IOState *tbox_buffers)
{
    if (!element || !IsTextbox(element))
    {
        RevertTextChanges(element, tbox_buffers);
        return;
    }

    if (!IsEditableTextbox(element))
    {
        RevertTextChanges(element, tbox_buffers);
        return;
    }

    const char *text = element->data.textbox.text.string;

    if (element->data.textbox.binding)
    {
        // Migrated path: parse -> validate -> sink-write through the symmetric core. For a stable
        // address sink with no validator this is byte-identical to the legacy binder commit.
        if (!Binding_Commit(element->data.textbox.binding, text))
        {
            RevertTextChanges(element, tbox_buffers);
            return;
        }
    }
    else if (element->data.textbox.binder)
    {
        // Legacy path for fields not yet migrated. Additive - do not break unmigrated callers.
        if (!Binder_ValidateAndWrite(element->data.textbox.binder, text))
        {
            RevertTextChanges(element, tbox_buffers);
            return;
        }
    }
    else
    {
        // Neither carrier: nothing to commit to (matches the old binder-missing revert).
        RevertTextChanges(element, tbox_buffers);
        return;
    }

    // Clear buffers
    ResetTextBuffers(tbox_buffers);
}

// HANDLER - MOUSE CLICK
void HandleTextBoxClick(UIElement *clicked)
{
    if (!clicked || !clicked->is_enabled)
        return;

    // If we clicked the same element that already has focus, do nothing
    if (G_UIState.focused_element == clicked)
        return;

    // 2. Clear focus from the previous element (if any)
    // if (G_UIState.focused_element != NULL)
    // {
    //     G_UIState.focused_element->is_focused = false;
    //     // Optional: Trigger an "OnBlur" event here if needed
    // }

    // Assign focus to the new element
    // G_UIState.focused_element = clicked;
    // clicked->is_focused = true;

    // Move the cursor to the end of the text string
    // This allows the user to start typing immediately after what's already there
    if (IsEditableTextbox(clicked))
    {
        int length = strlen(clicked->data.textbox.text.string);
        clicked->data.textbox.cursor_position = length;
    }
}

// Whether a character can go in a text field: the printable ASCII the bitmap fonts draw (a space up to '}').
static bool IsTextboxCharacter(int character)
{
    return character >= 32 && character <= 125;
}
void UpdateTextIO()
{
    if (G_UIState.focused_element && !G_UIState.focused_element->is_enabled)
    {
        RevertTextChanges(G_UIState.focused_element, &tbox_io_buffers);
        ClearTextFocus(&tbox_io_buffers);
        return;
    }

    if (!IsEditableTextbox(G_UIState.focused_element))
        return;

    char *output_buf = G_UIState.focused_element->data.textbox.text.string;

    // "Snapshot" for Undo/Cancel
    // If this is the very first time we are typing, save the original state
    if (!HasPendingTextEdit(&tbox_io_buffers) && tbox_io_buffers.temp_buffer.string[0] == '\0')
    {
        SnapshotTextBuffers(&tbox_io_buffers, output_buf);
    }

    // Handle Character Input. With Ctrl held the characters are shortcuts (copy, cut, paste below), not text, so they are
    // read and dropped.
    const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    int key = GetCharPressed();
    while (key > 0)
    {
        int current_len = strlen(output_buf);

        if (!ctrl && current_len < MAX_TEXTBOX_CHARS - 1 && IsTextboxCharacter(key))
        {
            output_buf[current_len] = (char)key;
            output_buf[current_len + 1] = '\0';

            tbox_io_buffers.has_pending_edit = true;
        }
        key = GetCharPressed();
    }

    // Handle Backspace
    if (IsKeyPressed(KEY_BACKSPACE))
    {
        int len = strlen(output_buf);
        if (len > 0)
        {
            output_buf[len - 1] = '\0';
            tbox_io_buffers.has_pending_edit = true;
        }
    }

    // Clipboard. A field has no selection or caret, so Ctrl+C copies the field's whole text, Ctrl+X copies it and clears the
    // field, and Ctrl+V appends the clipboard's first line (the characters a field accepts, as far as it has room), as
    // typing does. A cut or paste is a pending edit: Enter commits it and Esc puts the field back.
    if (ctrl && IsKeyPressed(KEY_C))
    {
        Clipboard_SetText(output_buf);
    }
    if (ctrl && IsKeyPressed(KEY_X))
    {
        Clipboard_SetText(output_buf);
        output_buf[0] = '\0';
        tbox_io_buffers.has_pending_edit = true;
    }
    if (ctrl && IsKeyPressed(KEY_V))
    {
        char pasted[MAX_TEXTBOX_CHARS * 4]; // Longer text is cut: a field holds at most MAX_TEXTBOX_CHARS - 1 anyway
        if (Clipboard_GetText(pasted, sizeof pasted))
        {
            int length = (int)strlen(output_buf);
            for (const char *c = pasted; *c != '\0' && *c != '\n' && *c != '\r' && length < MAX_TEXTBOX_CHARS - 1; c++)
            {
                if (IsTextboxCharacter((unsigned char)*c))
                {
                    output_buf[length++] = *c;
                }
            }
            output_buf[length] = '\0';
            tbox_io_buffers.has_pending_edit = true;
        }
    }

    // Handle Escape (Cancel/Undo)
    if (IsKeyPressed(KEY_ESCAPE))
    {
        // Restore from backup
        safe_strncpy(output_buf, tbox_io_buffers.temp_buffer.string, MAX_TEXTBOX_CHARS);
        // Reset tracking buffers
        ClearTextFocus(&tbox_io_buffers);
    }

    // Handle Enter (Commit)
    if (IsKeyPressed(KEY_ENTER))
    {
        HandleTextCommit(G_UIState.focused_element, &tbox_io_buffers);
        ClearTextFocus(&tbox_io_buffers);
    }
}

// ----------------------------------------------------------------------------------
// Utility Functions
void ClearUIFocus()
{
    if (G_UIState.focused_element)
    {
        G_UIState.focused_element->is_focused = false;
        G_UIState.focused_element = NULL;
    }
}

// Reset transient input state such as text buffers and keyboard focus.
// Call this before tearing down and rebuilding the UI to avoid stale references.
void ResetUIInputState(void)
{
    ResetTextBuffers(&tbox_io_buffers);
    ClearUIFocus();
}

void UpdateUIFocus(UIElement *element)
{
    if (element && !element->is_enabled)
    {
        return;
    }

    if (G_UIState.focused_element)
    {
        G_UIState.focused_element->is_focused = false;
    }
    G_UIState.focused_element = element;
    if (G_UIState.focused_element)
    {
        G_UIState.focused_element->is_focused = true;
        LOG_INFO("FOCUS CHANGE: [%s]\n", GetElementTypeName(element->type));
    }
}

void UpdateDragFocus(UIElement *element, Vector2d mouse_coords)
{
    DragInteractionState *drag_ctx = GetUIDragContext();

    if (!element || !element->is_enabled)
    {
        return;
    }

    // Drag math operates in fixed local units without changing layout until a drag starts.
    Vector2d initial_element_offset;
    if (element->parent && element->resolved_offset.offset_mode == OFFSET_PERCENT)
    {
        float content_area_w = fmaxf(0.0f, element->parent->local_box.dimensions.x - (element->parent->padding.x * 2.0f));
        float content_area_h = fmaxf(0.0f, element->parent->local_box.dimensions.y - (element->parent->padding.y * 2.0f));

        initial_element_offset = (Vector2d){
            content_area_w * element->authored_offset.offset.x,
            content_area_h * element->authored_offset.offset.y};
    }
    else
    {
        initial_element_offset = element->authored_offset.offset;
    }

    DragInteraction_BeginCapture(drag_ctx, DRAG_TARGET_UI_ELEMENT, element, initial_element_offset);
    LOG_INFO("DRAG FOCUS CHANGE: [%s]\n", GetElementTypeName(element->type));
}

void InitTextBuffers(UIElement *e, Text_64_IOState *t_bufs)
{
    ResetTextBuffers(t_bufs);

    if (IsTextbox(e))
    {
        SnapshotTextBuffers(t_bufs, e->data.textbox.text.string);
    }
}

UIElement *ResolveUIRootTarget(Vector2d mouse_coords)
{
    // Modal gate: while a confirmation dialog is open ONLY its tree can be hit, so a click or hover over any panel,
    // the toolbar or the popup finds nothing (NULL) and the dialog swallows it.
    UIElement *dialog_root = ConfirmDialog_GetRoot();
    if (dialog_root)
    {
        return GetElementAt(dialog_root, mouse_coords);
    }

    // Topmost first: the popup, then the panels (the Entity Mgmt root covers the left dock region).
    UIElement *roots[] = {
        Dropdown_GetRoot(), // An open dropdown list is over every panel
        ToolOptions_GetRoot(), // So is an open tool options card
        GetPopupMenuRoot(),
        GetUtilityPanelRoot(),
        GetVisualPanelRoot(),
        GetStateManagerRoot(),
        GetWorldManagerRoot(),
        GetToolbarRoot()};

    for (int i = 0; i < (int)ARRAY_COUNT(roots); i++)
    {
        if (!roots[i])
        {
            continue;
        }

        UIElement *target = GetElementAt(roots[i], mouse_coords);

        if (target)
        {
            return target;
        }
    }

    return NULL;
}

