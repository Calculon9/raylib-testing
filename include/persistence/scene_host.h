#ifndef SCENE_HOST_H
#define SCENE_HOST_H
// What saving and loading need from the running application (camera, drag state, clearing UI state that points into
// the old scene). Persistence sits below the UI and system layers, so the application registers these hooks at
// start-up instead of persistence including those layers. Every wrapper is safe to call with no host registered.
#include <stdbool.h>
#include "camera/camera.h"
typedef struct SceneHost
{
    void (*get_camera)(Camera2d *out);        // Current camera, written into the save
    void (*set_camera)(const Camera2d *camera); // Applies the camera read from a save
    bool (*drag_active)(void);                // True while a drag holds a transient world state (refuse save and load)
    void (*reset_transient)(void);            // Drops input, selection and popups that reference the old scene
} SceneHost;
// Registers the hooks (copied). Pass NULL to unregister.
void SceneIO_SetHost(const SceneHost *host);
void SceneHost_GetCamera(Camera2d *out);
void SceneHost_SetCamera(const Camera2d *camera);
bool SceneHost_DragActive(void);
void SceneHost_ResetTransient(void);
#endif