// Registered application hooks for the scene save and load code (see scene_host.h).
#include "persistence/scene_host.h"
static SceneHost s_host;
// Registers the application hooks, or clears them when `host` is NULL.
void SceneIO_SetHost(const SceneHost *host)
{
    s_host = host ? *host : (SceneHost){0};
}
// Current camera; left untouched when no host is registered, so callers should pre-fill their fallback.
void SceneHost_GetCamera(Camera2d *out)
{
    if (s_host.get_camera)
    {
        s_host.get_camera(out);
    }
}
// Applies a loaded camera.
void SceneHost_SetCamera(const Camera2d *camera)
{
    if (s_host.set_camera)
    {
        s_host.set_camera(camera);
    }
}
// Whether a drag is in progress (false with no host).
bool SceneHost_DragActive(void)
{
    return s_host.drag_active && s_host.drag_active();
}
// Clears application state that points into the scene about to be destroyed.
void SceneHost_ResetTransient(void)
{
    if (s_host.reset_transient)
    {
        s_host.reset_transient();
    }
}