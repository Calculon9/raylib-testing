/**********************************************************************************************
*
USER DATA MODULE
*
The folder the player's own files live in: the save slots (saves/) and the options (settings.json). Every build of the
game shares it, so a Debug, Profile and Release build see the same scenes and settings, and deleting or rebuilding a
build folder never loses them. Game data that ships with the build (resources, prefabs, tiles) is not user data.
*
The folder is resolved once, on first use:
  1. the GAME_USER_DIR environment variable, when set and not empty (the lab scripts point it at a scratch folder, so a
     scripted run never touches the real saves);
  2. else USER_DATA_DIR, set by CMake (the repository's user/ folder on desktop builds);
  3. else the working directory (a Web build, or a build configured without it).
*
**********************************************************************************************/
#ifndef USER_DATA_H
#define USER_DATA_H
#include <stdbool.h>
#include <stddef.h>
// The user data folder: "" (the working directory) or a path ending in '/'. Never NULL.
const char *UserData_Dir(void);
// `relative` inside the user data folder (e.g. "settings.json", "saves/quicksave.json") into `out`. False (out is "")
// when it does not fit.
bool UserData_Path(const char *relative, char *out, size_t out_size);
// Make sure the user data folder exists, and `relative_dir` inside it when given (one level, e.g. "saves"; NULL or ""
// for the folder alone). False when a folder could not be made.
bool UserData_EnsureDir(const char *relative_dir);
#endif // USER_DATA_H
