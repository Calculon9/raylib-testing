/*******************************************************************************************
 *
 *   raylib game template
 *
 *   <Game title>
 *   <Game description>
 *
 *   This game has been created using raylib (www.raylib.com)
 *   raylib is licensed under an unmodified zlib/libpng license (View raylib.h for details)
 *
 *   Copyright (c) 2021 Ramon Santamaria (@raysan5)
 *
 ********************************************************************************************/

#include "raylib.h"
#include "system/screen.h" // NOTE: Declares global (extern) variables and screens functions
#include "system/systems.h"
#include "system/ui_system.h"
#include "system/universe_system.h"
#include "system/viewport_system.h"
#include "entities/entity_catalogue.h"
#include "combat/projectile.h" // Projectile_InitTemplates
#include "system/texture_registry.h" // TextureRegistry_Init
#include "system/ui/world_manager_system.h"
#include "system/debug_overlay_system.h"
#include "editor/geometry_editor.h"
#include "input/drag_interaction.h"
#include "input/input_system.h"
#include "common/log.h"            // Log_InitFromEnvironment
#include "system/log_bridge.h"     // LogBridge_Install
#include "system/frame_profiler.h" // PROFILER
#include "system/post_process.h"   // PostFX_* world-layer render styles
#include "system/gfx2d.h"          // Gfx2d_BeginClip / Gfx2d_EndClip around the world layer
#include "system/gfx3d.h"          // Gfx3d_Shutdown (the 3D view's shader)
#include "system/graphics_settings.h" // GraphicsSettings_* (settings.json: MSAA, VSync, FPS cap)
#include "persistence/scene_io.h"     // SceneIO_RequestLoadLatest (reopen the last save at start-up)
#include "world/matter_bench.h"       // MatterBench_FrameTestStep (the matter frame test, MATTER_FRAMETEST only)
#include "system/light_map.h"         // LightMap_Shutdown
#include "system/bloom.h"             // Bloom_Apply / Bloom_Shutdown
#include "system/custom_filter.h"     // CustomFilter_Apply / CustomFilter_Shutdown

// The effects hold the custom filter's tuning values, which it reads as one block.
_Static_assert(POSTFX_CUSTOM_PARAMS == CUSTOM_FILTER_PARAMS, "The custom filter's tuning value counts must match");
#include "system/ui/confirm_dialog.h" // ConfirmDialog_IsOpen (modal hotkey gate)
#include <stddef.h>
#if defined(PLATFORM_WEB)
#include <emscripten/emscripten.h>
#endif

//----------------------------------------------------------------------------------
// Screen Types and Gameplay Screen Functions Declaration
// NOTE: The LOGO and TITLE screens were archived and have since been deleted (see git history);
// only the enum values the screen table still indexes remain.
//----------------------------------------------------------------------------------
typedef enum GameScreen { UNKNOWN = -1, LOGO = 0, TITLE, GAMEPLAY } GameScreen;

// The gameplay screen's lifecycle. UnloadGameplayScreen is defined in world_system.c; the other
// three are defined further down this file.
void InitGameplayScreen(void);
void UpdateGameplayScreen(void);
void DrawGameplayScreen(void);
void UnloadGameplayScreen(void);

//----------------------------------------------------------------------------------
// Shared Variables Definition (global)
// NOTE: `font` is declared in system/systems.h; the rest are used only in this file.
//----------------------------------------------------------------------------------
GameScreen currentScreen = GAMEPLAY;
FrameCounter frame_counter = {0};
size_t memory_allocated = 0.0f;
Font font = {0};
Music music = {0};
Sound fxCoin = {0};
// The window's size in pixels: set once in main from the saved window mode (GRAPHICS tab) after InitWindow, then
// read-only. The values here are the default 1800 x 900 window.
int screenWidth = 1800;
int screenHeight = 900;

//----------------------------------------------------------------------------------
// Global Variables Definition (local to this module)
//----------------------------------------------------------------------------------
int screen_resolution_scalar = 0; // <= 0 uses dynamic world scaling from target logical height
static float viewport_target_game_logical_height = 18.0f;
static int viewport_ui_scale_override = 0;

// Required variables to manage screen transitions (fade-in, fade-out)
typedef struct
{
    float alpha;
    bool active;
    bool fade_out;
    GameScreen from_screen;
    GameScreen to_screen;
} ScreenTransition;

static ScreenTransition transition_state = {
    .alpha = 0.0f,
    .active = false,
    .fade_out = false,
    .from_screen = UNKNOWN,
    .to_screen = UNKNOWN,
};

typedef struct
{
    void (*init_direct_fn)(void);
    void (*init_transition_fn)(void);
    void (*update_fn)(void);
    void (*draw_fn)(void);
    void (*unload_fn)(void);
    int (*finish_fn)(void);
} ScreenHandler;

typedef struct
{
    GameScreen source_screen;
    GameScreen target_screen;
    int expected_finish_code;
    bool match_nonzero;
} ScreenFinishTransitionRule;

static void InitGameplayDirectScreen(void)
{
    InitViewportLayout(screenWidth, screenHeight, screen_resolution_scalar);
}

static const ScreenHandler screen_handlers[GAMEPLAY + 1] = {
    [GAMEPLAY] = {
        .init_direct_fn = InitGameplayDirectScreen,
        .init_transition_fn = InitGameplayScreen,
        .update_fn = UpdateGameplayScreen,
        .draw_fn = DrawGameplayScreen,
        .unload_fn = UnloadGameplayScreen,
        .finish_fn = NULL,
    },
};

// Screen transitions removed: LOGO and TITLE screens removed (see git history)
static const ScreenFinishTransitionRule screen_finish_transition_rules[] = {
};

static const ScreenHandler *GetScreenHandler(GameScreen screen)
{
    if (screen < LOGO || screen > GAMEPLAY)
    {
        return NULL;
    }

    return &screen_handlers[(int)screen];
}

static void TransitionToScreen(int screen);

static bool ResolveRequestedTransition(GameScreen screen, int finish_code, GameScreen *next_screen)
{
    if (!next_screen)
    {
        return false;
    }

    for (size_t i = 0; i < ARRAY_COUNT(screen_finish_transition_rules); i++)
    {
        const ScreenFinishTransitionRule rule = screen_finish_transition_rules[i];
        bool matched = false;

        if (rule.source_screen != screen)
        {
            continue;
        }

        if (rule.match_nonzero)
        {
            matched = (finish_code != 0);
        }
        else
        {
            matched = (finish_code == rule.expected_finish_code);
        }

        if (matched)
        {
            *next_screen = rule.target_screen;
            return true;
        }
    }

    return false;
}

static void InitScreenForMode(GameScreen screen, bool use_transition_init)
{
    const ScreenHandler *handler = GetScreenHandler(screen);
    if (!handler)
    {
        return;
    }

    if (use_transition_init)
    {
        if (handler->init_transition_fn)
        {
            handler->init_transition_fn();
        }
    }
    else if (handler->init_direct_fn)
    {
        handler->init_direct_fn();
    }

    currentScreen = screen;
}

static void UpdateCurrentScreenAndTransition(void)
{
    const ScreenHandler *handler = GetScreenHandler(currentScreen);
    if (!handler)
    {
        return;
    }

    if (handler->update_fn)
    {
        handler->update_fn();
    }

    if (!handler->finish_fn)
    {
        return;
    }

    GameScreen next_screen = UNKNOWN;
    int finish_code = handler->finish_fn();
    if (ResolveRequestedTransition(currentScreen, finish_code, &next_screen))
    {
        TransitionToScreen(next_screen);
    }
}

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
static void TransitionToScreen(int screen); // Request transition to next screen
static void UpdateTransition(void);         // Update transition effect
static void DrawTransition(void);           // Draw transition effect (full-screen rectangle)
static void UpdateDrawFrame(void);          // Update and draw one frame

static void UnloadScreenData(GameScreen screen)
{
    const ScreenHandler *handler = GetScreenHandler(screen);
    if (handler && handler->unload_fn)
    {
        handler->unload_fn();
    }
}

//----------------------------------------------------------------------------------
// Program main entry point
//----------------------------------------------------------------------------------
int main(void)
{
    // Initialization
    //---------------------------------------------------------
    // Logging first: apply RAYLIB_LOG, then route raylib's own messages (including InitWindow's banner).
    Log_InitFromEnvironment();
    LogBridge_Install();

    // Graphics options: read settings.json, then set the flags fixed at window creation (MSAA, starting VSync).
    GraphicsSettings_Load();
    GraphicsSettings_ApplyWindowFlags();
    // The window mode's size (0 x 0 for borderless fullscreen = the monitor's size); the real size is read back, so the
    // layout below is built for the window actually created.
    GraphicsSettings_WindowCreateSize(&screenWidth, &screenHeight);
    InitWindow(screenWidth, screenHeight, "raylib game template");
    screenWidth = GetScreenWidth();
    screenHeight = GetScreenHeight();

    InitAudioDevice(); // Initialize audio device
    PostFX_Init();     // Load the render-style shader (needs the GL context from InitWindow)

    // Load global data (assets that must be available in all screens, i.e. font)
    font = LoadFont("resources/mecha.png");
    // music = LoadMusicStream("resources/ambient.ogg"); // TODO: Load music
    fxCoin = LoadSound("resources/coin.wav");

    SetMusicVolume(music, 1.0f);
    PlayMusicStream(music);

    // Setup and init first screen
    currentScreen = GAMEPLAY;
    InitGameplayScreen();
    // Reopen the most recent save, if there is one: queued now, loaded at the first frame's scene service point (the
    // same safe point as Ctrl+O). With no save the default start-up scene stays.
    SceneIO_RequestLoadLatest();

    frame_counter = InitFrameCounter();

    // Seed the random number generator using the current time
    srand(time(NULL));

    // Setup and init first screen
    // currentScreen = LOGO;
    // InitLogoScreen();

#if defined(PLATFORM_WEB)
    emscripten_set_main_loop(UpdateDrawFrame, 60, 1);
#else
    GraphicsSettings_ApplyLive(); // FPS cap, render style and render scale from the graphics settings
    while (!WindowShouldClose()) // Detect window close button or ESC key
    {
        UpdateDrawFrame();
        if (!MatterBench_FrameTestStep()) // Only with MATTER_FRAMETEST set: the matter frame test, then closes
        {
            break;
        }
    }
#endif

    // De-Initialization
    //--------------------------------------------------------------------------------------
    // Unload current screen data before closing
    UnloadScreenData(currentScreen);

    // Unload global data loaded
    PostFX_Shutdown();
    LightMap_Shutdown();
    Bloom_Shutdown();
    CustomFilter_Shutdown();
    Gfx2d_ShutdownLitSolids();
    Gfx3d_Shutdown();
    UnloadFont(font);
    UnloadMusicStream(music);
    UnloadSound(fxCoin);

    CloseAudioDevice(); // Close audio context

    CloseWindow(); // Close window and OpenGL context
    //--------------------------------------------------------------------------------------

    return 0;
}

//----------------------------------------------------------------------------------
// Module Functions Definition
//----------------------------------------------------------------------------------
// Request transition to next screen
static void TransitionToScreen(int screen)
{
    transition_state.active = true;
    transition_state.fade_out = false;
    transition_state.from_screen = currentScreen;
    transition_state.to_screen = (GameScreen)screen;
    transition_state.alpha = 0.0f;
}

// Update transition effect (fade-in, fade-out)
static void UpdateTransition(void)
{
    if (!transition_state.fade_out)
    {
        transition_state.alpha += 0.05f;

        // NOTE: Due to float internal representation, condition jumps on 1.0f instead of 1.05f
        // For that reason we compare against 1.01f, to avoid last frame loading stop
        if (transition_state.alpha > 1.01f)
        {
            transition_state.alpha = 1.0f;

            // Unload current screen
            UnloadScreenData(transition_state.from_screen);

            // Load next screen
            InitScreenForMode(transition_state.to_screen, true);

            // Activate fade out effect to next loaded screen
            transition_state.fade_out = true;
        }
    }
    else // Transition fade out logic
    {
        transition_state.alpha -= 0.02f;

        if (transition_state.alpha < -0.01f)
        {
            transition_state.alpha = 0.0f;
            transition_state.fade_out = false;
            transition_state.active = false;
            transition_state.from_screen = UNKNOWN;
            transition_state.to_screen = UNKNOWN;
        }
    }
}

// Draw transition effect (full-screen rectangle)
static void DrawTransition(void)
{
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Fade(BLACK, transition_state.alpha));
}

// Update and draw game frame
static void UpdateDrawFrame(void)
{
    PROFILE_FRAME_BEGIN(); // PROFILER
    UpdateFrameCounter(&frame_counter);
    memory_allocated = GetCurrentMemoryAllocated();
    // Update
    //----------------------------------------------------------------------------------
    // UpdateMusicStream(music);       // NOTE: Music keeps playing between screens

    PROFILE_BEGIN(PROF_UPDATE); // PROFILER
    if (!transition_state.active)
    {
        UpdateCurrentScreenAndTransition();
    }
    else
        UpdateTransition(); // Update transition (fade-in, fade-out)
    PROFILE_END(PROF_UPDATE); // PROFILER
    //----------------------------------------------------------------------------------

    // Draw
    //----------------------------------------------------------------------------------
    PROFILE_BEGIN(PROF_DRAW); // PROFILER
    BeginDrawing();

    ClearBackground(RAYWHITE);

    const ScreenHandler *draw_handler = GetScreenHandler(currentScreen);
    if (draw_handler && draw_handler->draw_fn)
    {
        draw_handler->draw_fn();
    }

    // Draw full screen rectangle in front of everything
    if (transition_state.active)
        DrawTransition();

    // DrawFPS(10, 10);

    PROFILE_END(PROF_DRAW); // PROFILER
    PROFILE_BEGIN(PROF_ENDDRAW); // PROFILER
    EndDrawing();
    PROFILE_END(PROF_ENDDRAW); // PROFILER
    PROFILE_FRAME_END(); // PROFILER
    //----------------------------------------------------------------------------------
}

void InitGameplayScreen(void)
{
    SetViewportTargetLogicalHeight(viewport_target_game_logical_height);
    SetViewportUIScaleScalar(viewport_ui_scale_override);
    InitViewportLayout(screenWidth, screenHeight, screen_resolution_scalar);
    // Load the projectile templates BEFORE the prefab catalogue: prefab "projectile" names resolve
    // against this table while the prefabs are parsed. Template sprites resolve their textures at load, so
    // the texture registry must exist first (InitWindow has already run in main; the call is idempotent,
    // so the later one in InitUniverseSystem is a no-op).
    TextureRegistry_Init();
    Projectile_InitTemplates();
    // Populate the prefab catalogue before the UI mounts: the toolbar selecter and the detail
    // strip both read Catalogue_Count()/GetParams() as soon as InitUI builds them.
    InitEntityCatalogue();
    InitUniverseSystem(); // Initialise the universe system with independent universe coordinates
    InitWorldSystem();
    InitUI();
}

// Draw the gameplay screen. The frame is first cleared to the active palette's panel background
// role, so any area not covered by the world viewport or a panel (for example the band below the
// viewport, reserved for future UI) matches the dark panel frame instead of the default clear colour.
void DrawGameplayScreen(void)
{
    const ColourRgba panel_background = UIPalette_GetActive()->panel_background;
    ClearBackground((Color){panel_background.r, panel_background.g, panel_background.b, panel_background.a});
    // World layer goes through the optional retro post-process (pass-through when the style is
    // NONE). Only the game viewport is composited; the UI then draws on top at native resolution.
    // The whole world layer is clipped to the game viewport, so geometry projected past its edges (for
    // example the near ground under a tilted camera) cannot spill into the band below it.
    Vector2d viewport_size = {game_viewport.pixel_end.x - game_viewport.pixel_origin.x,
                              game_viewport.pixel_end.y - game_viewport.pixel_origin.y};
    // The 3D view's sun shadow map goes first: it renders into its own framebuffer, which cannot happen while the
    // clip or the post-process layer's target is open (3D view only; the 2D view draws nothing here).
    DrawUniverseShadows();
    Gfx2d_BeginClip(game_viewport.pixel_origin, viewport_size);
    // A lit frame (the 2D view's ambience or point lights) holds its layers until the light map is built, then the
    // post-process multiplies the light in before its levels and dither, so lit colours are reduced like the rest.
    PostFX_BeginScene(game_viewport.pixel_origin, game_viewport.pixel_end, UniverseLightingActive());
    DrawUniverse();
    PostFX_EndDrawing();
    DrawUniverseLighting(); // Builds the light map (laid over the viewport here only when the post-process cannot)
    PostFX_EndScene();
    // Your own filter (resources/shaders/custom.fs) over the lit world layer, before bloom so what it brightens blooms.
    const PostFxEffects effects = PostFX_GetEffects();
    if (effects.custom == POSTFX_SWITCH_ON)
    {
        CustomFilter_Apply(game_viewport.pixel_origin, viewport_size, effects.custom_params);
    }
    // Bloom on the finished, lit world layer (nothing while it is off), before the overlays so they stay crisp.
    Bloom_Apply(game_viewport.pixel_origin, viewport_size, effects.bloom, (int)effects.bloom_size, effects.bloom_threshold);
    DrawUniverseOverlays(); // Editor overlays at native resolution, still clipped to the viewport
    Gfx2d_EndClip();
    DrawUI();
    DrawGlobalDebugOverlays();
}

void UpdateGameplayScreen(void)
{
    // These hotkeys are read straight from the keyboard, outside the input route chain, so a modal confirmation
    // dialog gates them here (the chain itself is gated in UpdateInputSystem). Together that is the whole gate.
    if (!ConfirmDialog_IsOpen())
    {
        UpdateDebugOverlayHotkeys(screenWidth, screenHeight, screen_resolution_scalar,
                                  &viewport_target_game_logical_height,
                                  &viewport_ui_scale_override);

        // Backtick cycles the world render style: none -> 16-bit -> 8-bit -> none.
        if (IsKeyPressed(KEY_GRAVE))
        {
            GraphicsSettings_SetRenderStyle(PostFX_NextStyle()); // Next preset, remembered for the next run
        }
    }

    int mouse_x = GetMouseX();
    int mouse_y = GetMouseY();
    InputFrame input = {
        .pointer_position = {(float)mouse_x, (float)mouse_y},
        .left_pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT),
        .left_down = IsMouseButtonDown(MOUSE_BUTTON_LEFT),
        .left_released = IsMouseButtonReleased(MOUSE_BUTTON_LEFT),
        .right_pressed = IsMouseButtonPressed(MOUSE_BUTTON_RIGHT),
        .right_down = IsMouseButtonDown(MOUSE_BUTTON_RIGHT),
        .right_released = IsMouseButtonReleased(MOUSE_BUTTON_RIGHT),
        .delete_pressed = IsKeyPressed(KEY_DELETE),
        .wheel_delta = GetMouseWheelMove(),
        .ctrl_down = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL),
        .shift_down = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT),
        .alt_down = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)};

    UpdateInputSystem(&input);
}
