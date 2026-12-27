/**********************************************************************************************
*
POINTER INPUT MODULE
*
**********************************************************************************************/
#ifndef POINTER_INPUT_H
#define POINTER_INPUT_H

#include <stdbool.h>
#include "math/cvectors2d.h"

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef enum
{
    POINTER_BUTTON_LEFT,
    POINTER_BUTTON_RIGHT
} PointerButton;

// How far (screen pixels) a press must travel from where it began to become a drag, the same for every surface.
#define INPUT_DRAG_THRESHOLD_PIXELS 5.0f

typedef struct
{
    Vector2d initial_pos;
    Vector2d current_pos;
    Vector2d previous_pos;
    int left_button_hold_ticks;
    int right_button_hold_ticks;
    // The press has travelled past INPUT_DRAG_THRESHOLD_PIXELS at some point. Latched until the next press (or a
    // reset), so a drag stays a drag when the pointer comes back near where it began, and is never taken for a click.
    bool dragged;
} PointerState;

typedef struct
{
    Vector2d pointer_position;
    bool left_pressed;
    bool left_down;
    bool left_released;
    bool right_pressed;
    bool right_down;
    bool right_released;
    bool delete_pressed;
    float wheel_delta;
    bool ctrl_down;    // Either Ctrl held this frame (selection add/toggle modifier).
    bool shift_down;   // Either Shift held this frame (selection add/toggle modifier).
    bool alt_down;     // Either Alt held this frame (a click then also chooses the collider piece under the pointer).
} InputFrame;

void UpdatePointerState(PointerButton button, PointerState *pointer_state, Vector2d pointer_pos);
void ResetPointerState(PointerState *pointer_state);
Vector2d Pointer_GetTravelDelta(PointerState pointer_state);
float Pointer_GetTravelMagnitude(PointerState pointer_state);
// A click: held for fewer than max_hold_ticks, within max_travel_pixels of where it began, and never dragged.
bool Pointer_IsClick(PointerState pointer_state, int max_hold_ticks, float max_travel_pixels);
// A drag: the press has dragged (latched), or is now more than min_travel_pixels from where it began.
bool Pointer_IsDrag(PointerState pointer_state, float min_travel_pixels);

#endif
