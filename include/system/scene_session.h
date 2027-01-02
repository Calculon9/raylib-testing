#ifndef SCENE_SESSION_H
#define SCENE_SESSION_H
// Application side of scene save and load: the SceneHost hooks and the load confirmation dialog.
// Registers the hooks persistence needs (camera, drag state, clearing selection). Call once at start-up.
void SceneSession_Init(void);
// Load with confirmation: checks the slot (SceneIO_CanLoad, which sets the status text on refusal), then opens the
// confirmation dialog; only its LOAD button queues the load. Hotkey, toolbar and commands use this.
void ScenePrompt_Load(const char *slot_name);
#endif