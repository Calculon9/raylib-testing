/**********************************************************************************************
*
SHADERS MODULE
*
Where the shader files are read from, and recompiling them all while the game runs (the GRAPHICS tab's
RECOMPILE SHADERS button, or F5). Each shader recompiles on its own: one that compiles replaces the running
version straight away, one that does not is left out and the running version keeps going, with the GLSL
error (and its line number) in the log. So a half-finished edit can be tried without risk.
*
In a debug build the files are read from the source tree (RESOURCE_SOURCE_DIR, set by CMake), so an edit
saved there is picked up by the next recompile without a rebuild; otherwise from the copy CMake puts beside
the executable.
*
**********************************************************************************************/
#ifndef SHADERS_H
#define SHADERS_H

#ifdef RESOURCE_SOURCE_DIR
#define SHADER_DIR RESOURCE_SOURCE_DIR "shaders/"
#else
#define SHADER_DIR "resources/shaders/"
#endif

// The path of shader file `name` (a string literal, e.g. SHADER_PATH("bloom.fs")), joined at compile time.
#define SHADER_PATH(name) SHADER_DIR name

// Recompile every shader from its file: the render styles, lit solids, bloom and the custom filter. Logs how many
// compiled; the ones that did not keep their running version.
void Shaders_RecompileAll(void);

#endif // SHADERS_H
