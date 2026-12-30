/**********************************************************************************************
*
USER DATA MODULE (implementation)
*
Resolves the user data folder once (see filesystem/user_data.h) into a fixed buffer, always ending in '/' unless it is
the working directory. Folders are made with FS_MakeDirectory, which makes one level, so the user folder is made before
the folder inside it.
*
**********************************************************************************************/
#include "filesystem/user_data.h"
#include <stdio.h>  // snprintf
#include <stdlib.h> // getenv
#include <string.h> // strlen
#include "filesystem/filesystem.h" // FS_MakeDirectory
#define USER_DATA_PATH_MAX 260
static char s_user_dir[USER_DATA_PATH_MAX];
static bool s_resolved = false;
// Copy `dir` into the resolved folder, with a '/' added when it does not end in one (an empty dir stays empty).
static void SetUserDir(const char *dir)
{
    const size_t length = strlen(dir);
    const bool has_slash = length > 0 && (dir[length - 1] == '/' || dir[length - 1] == '\\');
    const int written = snprintf(s_user_dir, sizeof s_user_dir, "%s%s", dir, (length > 0 && !has_slash) ? "/" : "");
    if (written < 0 || (size_t)written >= sizeof s_user_dir)
    {
        s_user_dir[0] = '\0'; // Too long to use: fall back to the working directory
    }
}
const char *UserData_Dir(void)
{
    if (!s_resolved)
    {
        const char *override_dir = getenv("GAME_USER_DIR");
#if defined(USER_DATA_DIR)
        const char *built_in = USER_DATA_DIR;
#else
        const char *built_in = "";
#endif
        SetUserDir((override_dir && override_dir[0] != '\0') ? override_dir : built_in);
        s_resolved = true;
    }
    return s_user_dir;
}
bool UserData_Path(const char *relative, char *out, size_t out_size)
{
    if (!out || out_size == 0)
    {
        return false;
    }
    const int written = snprintf(out, out_size, "%s%s", UserData_Dir(), relative ? relative : "");
    if (written < 0 || (size_t)written >= out_size)
    {
        out[0] = '\0';
        return false;
    }
    return true;
}
// Make one folder given with or without a trailing slash ("" is the working directory, which exists).
static bool MakeFolder(const char *path)
{
    char folder[USER_DATA_PATH_MAX];
    const int written = snprintf(folder, sizeof folder, "%s", path);
    if (written < 0 || (size_t)written >= sizeof folder)
    {
        return false;
    }
    size_t length = strlen(folder);
    while (length > 0 && (folder[length - 1] == '/' || folder[length - 1] == '\\'))
    {
        folder[--length] = '\0';
    }
    return length == 0 || FS_MakeDirectory(folder);
}
bool UserData_EnsureDir(const char *relative_dir)
{
    if (!MakeFolder(UserData_Dir()))
    {
        return false;
    }
    if (!relative_dir || relative_dir[0] == '\0')
    {
        return true;
    }
    char path[USER_DATA_PATH_MAX];
    return UserData_Path(relative_dir, path, sizeof path) && MakeFolder(path);
}
