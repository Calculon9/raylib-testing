/**********************************************************************************************
*
SYSTEMS MODULE
*
**********************************************************************************************/
#ifndef SYSTEMS_H
#define SYSTEMS_H
#include "common/common.h"
#include "math/coordinate_space.h"
#include "camera/camera.h"
#include "input/drag_interaction.h"
#include "input/pointer_input.h"
#include "raylib.h"
#include "system/utility_system.h"
#include "system/viewport_system.h"
#include "system/ui/ui_state.h"
#include "ui/binding.h" // BindingValueType / BindingQueryFn / BindingSinkFn for the textbox binding helpers
// #include "system/ui_system.h"
// #include "ui/ui.h"

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------

typedef enum
{
    FLOAT,
    INT,
    VECTOR2D,
    STRING64,
    STRING128,
    STRING256,
    VECTOR3D // A 3D vector (x, y, z): type="vector3" fields, shown as three stacked component boxes
} DataType;

typedef struct TextboxField
{
    UIElement *textbox;
    DataType data_type;
    void *data_bind;
    int precision;
    const char *empty_text;
} TextboxField;

typedef enum
{
    PAUSED,
    EDITING,
    RUNNING,
} WorldMode;

typedef struct World World;
typedef struct World2d World2d;
typedef struct World3d World3d;

//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

extern Font font;
extern FrameCounter frame_counter;
extern int screen_resolution_scalar;
extern size_t memory_allocated;
extern int screenWidth;  // Window size in pixels, set at start-up from the saved window mode (read-only after)
extern int screenHeight;
//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
//----------------------------------------------------------------------------------
// Utility Functions Declaration
//----------------------------------------------------------------------------------
FrameCounter InitFrameCounter();
void UpdateFrameCounter(FrameCounter *fc);
size_t GetCurrentMemoryAllocated();
//----------------------------------------------------------------------------------
// UI Functions Declaration
//----------------------------------------------------------------------------------
void InitUI(void);
void InitUtilityPanel(void);
void InitWorldManagerSystem(void);
void DrawWorldManagerSystem(void);
void DrawUtilityPanel(void);
UIElement *GetUtilityPanelRoot(void);
InputRouteResult UpdateUISystem(const InputFrame *input);
void DrawUI(void);
void ProcessUIInput(const InputFrame *input, bool cursor_in_region);
void HandleBtnSubmitClick(UIElement *btn);
//----------------------------------------------------------------------------------
// World Functions Declaration
//----------------------------------------------------------------------------------
InputRouteResult UpdateWorldSystem(const InputFrame *input, InputRouteResult prior_result);
// Advance the simulation one frame without reading any input (command drain, scene service point, world updates).
// Used while a modal dialog owns the input, so the worlds keep running (or stay paused) behind it.
void WorldSystem_TickSimulation(void);
// Arm an entity drag by universal id, beginning a DRAG_CONTEXT_GAME capture on that entity. Called
// by the universe stage's generic press classifier when the drag-target escalation lands on a
// movable, already-selected ENTITY; performs NO selection mutation (the entity is already selected).
// Returns true iff a capture was armed. `modified` is reserved for signature symmetry and unused.
bool WorldSystem_ArmEntityDragById(EntityId id, bool modified);
// The world a dragged entity or 3D body held at window pixel `pixel` belongs in (where a drag moves it): the deepest
// world with a present cell under the pointer (a hole hands it to the parent), else the root world.
EntityId WorldSystem_ResolveDropWorld(Vector2d pixel);
// The world a pixel of the game viewport belongs to (where a click selects and where the editor places new bodies: the
// spawn tool, the create menu, paste), and the pixel's point in that world's own frame (*out_local_point). It is the
// world that owns the body under the pixel, else the world the pick names, else the root world. Never NULL.
World *WorldSystem_ResolveWorldAtPixel(Vector2d pixel, Vector2d *out_local_point);
// Whether a drag may carry a body from world `source_world_id` into world `destination_world_id` under the worlds' entry
// rules (World_AllowsMoveBetween). A refusal shows its reason on the status line; the drag then keeps the body in its
// own world.
bool WorldSystem_DropAllowed(EntityId source_world_id, EntityId destination_world_id);

// Place 2D body `entity` of `world` with its anchor at `anchor` (clamped inside the world's grid) through the same
// path an entity drag moves it by: its bounds follow, its plane motion is stopped and its space map is kept in step. For
// tools that set an entity's place or turn directly (the transform tool).
void WorldSystem_PlaceEntity(Body2d *entity, World2d *world, Vector2d anchor);
// Switch a world between running and paused (Space in the editor, P in play mode); a world in neither mode is left.
void TogglePause(World *world);
// Drop the entity drag's motion snapshots without restoring them (and the multi-move arming): for when the dragged
// entity no longer exists as a 2D body (it became a 3D body), so a release must not write to it.
void WorldSystem_ForgetDragSnapshots(void);
// Scene-restore support. Reset clears drag snapshots, multi-move arming and the game drag capture without
// restoring any entity (never wakes). IsDragActive is true while a drag capture or snapshot exists.
void WorldSystem_ResetTransientState(void);
bool WorldSystem_IsDragActive(void);
void InitWorldSystem(void);
void InitUniverseSystem(void);
InputRouteResult UpdateUniverseSystem(const InputFrame *input, InputRouteResult prior_result);
//----------------------------------------------------------------------------------
// Integration Functions Declaration
//----------------------------------------------------------------------------------
void PipelineVectorToText(Vector2d input_vector, char *target_buffer, size_t target_buffer_bytes); //, NewtonProperty object_property);
void PipelineNumberToText(float input_float, int precision, char *target_buffer, size_t target_buffer_bytes); //, NewtonProperty object_property);
void BindTextbox(UIElement *textbox, void *data_bind);
void BindTextboxData(UIElement *textbox, DataType type, void *data_bind);
// Attach a STABLE (fixed-address) bidirectional binding: source and sink both target the same
// address, interpreted per DataType. No-op on a NULL textbox or an unresolvable DataType.
void BindTextboxStable(UIElement *textbox, DataType type, void *address, int precision);
// Attach a DYNAMIC binding driven by a panel-supplied query (read) and callback (write). The
// panel owns the "which address now / selected / clear-when-none" policy. No-op on NULL textbox.
void BindTextboxDynamic(UIElement *textbox, BindingValueType type, int precision,
                        BindingQueryFn query, BindingSinkFn write, int key);
void ClearTextbox(UIElement *textbox);
void ClearAndUnbindTextbox(UIElement *textbox);
void WriteTextboxText(UIElement *textbox, const char *value);
void WriteTextboxFloat(UIElement *textbox, float value, int precision);
void WriteTextboxVector(Vector2d value, UIElement *textbox);
void RefreshTextboxFields(const TextboxField *fields, size_t count);

//----------------------------------------------------------------------------------
// Viewport Functions Declaration
//----------------------------------------------------------------------------------
Vector2d ResolveGameViewportPixelCenter(void);
Vector2d ResolveGameViewportLocalCenter(void);
#endif
