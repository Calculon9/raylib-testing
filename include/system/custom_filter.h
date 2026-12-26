/**********************************************************************************************
*
CUSTOM FILTER MODULE
*
A filter of your own over the world layer, for experimenting: a fragment shader in
resources/shaders/custom.fs that is run over the finished, lit game viewport (after the light map,
before bloom, so whatever it makes bright still blooms). Its code can be edited while the game runs:
save it, then press RECOMPILE SHADERS (GRAPHICS tab) or F5 (system/shaders.h). A version that does not
compile is not used; the last good one keeps running and the GLSL error goes to the log.
*
In a debug build the file read is the one in the source tree (system/shaders.h), so an edit saved in the
editor is picked up by the next recompile; otherwise it is the copy beside the executable.
*
What the shader gets (see the comments in custom.fs):
  texture0    the lit world image (sample it at fragTexCoord)
  uTexSize    its size in pixels
  uTime       seconds since the game started
  uParams     four numbers set from the EFFECTS tab (Custom card: P1 .. P4), for tuning without editing
*
custom_filter_raylib.c is the only implementation file (the only one that includes raylib).
*
**********************************************************************************************/
#ifndef CUSTOM_FILTER_H
#define CUSTOM_FILTER_H

#include "math/cvectors2d.h" // Vector2d

// Number of tuning values passed to the shader as uParams.
#define CUSTOM_FILTER_PARAMS 4

// Run the custom filter over the window-pixel region at `origin`, `size` across (the game viewport), with `params`
// (CUSTOM_FILTER_PARAMS values). The shader is compiled on first use. Does nothing while no version of it has compiled.
void CustomFilter_Apply(Vector2d origin, Vector2d size, const float *params);

// Recompile the shader from its file. True when it compiled (and now runs); false keeps the running version.
bool CustomFilter_ReloadShader(void);

// Release the shader and image. Call before CloseWindow; safe when nothing was made.
void CustomFilter_Shutdown(void);

#endif // CUSTOM_FILTER_H
