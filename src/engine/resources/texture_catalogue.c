/**********************************************************************************************
*
TEXTURE CATALOGUE MODULE (implementation)
*
A fixed array of entries (a path and a label each), rebuilt by TextureCatalogue_Refresh from the generated names and the
image files in TEXTURE_FOLDER. See the header.
*
**********************************************************************************************/
#include "resources/texture_catalogue.h"
#include <stdio.h>  // snprintf
#include <stdlib.h> // qsort
#include <string.h>
#include "common/common.h"         // LOG_WARN
#include "filesystem/filesystem.h" // FS_ListDirectoryFiles / FS_FileStem
// One entry: the path a component stores and the text a picker shows.
typedef struct TextureEntry
{
    char path[TEXTURE_REGISTRY_PATH_MAX];
    char label[64];
} TextureEntry;
static TextureEntry s_entries[TEXTURE_CATALOGUE_MAX];
static int s_count = 0;
// The generated textures the registry makes by name (texture_registry.h), offered after "none".
static const char *const s_generated[] = {"@grain", "@cell:edge", "@cell:bevel", "@cell:dot", "@cell:plain"};
// The image types the folder's files may be (raylib loads each).
static const char *const s_extensions[] = {".png", ".jpg"};
// Add an entry (a path and its label); false when the list is full.
static bool AddEntry(const char *path, const char *label)
{
    if (s_count >= TEXTURE_CATALOGUE_MAX)
    {
        return false;
    }
    snprintf(s_entries[s_count].path, sizeof s_entries[s_count].path, "%s", path);
    snprintf(s_entries[s_count].label, sizeof s_entries[s_count].label, "%s", label);
    s_count++;
    return true;
}
// qsort order of the enumerated paths (the directory's own order is not guaranteed).
static int ComparePaths(const void *left, const void *right)
{
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}
void TextureCatalogue_Refresh(void)
{
    s_count = 0;
    AddEntry("", "none");
    for (size_t i = 0; i < sizeof s_generated / sizeof s_generated[0]; i++)
    {
        AddEntry(s_generated[i], s_generated[i]);
    }
    bool full = false;
    for (size_t e = 0; e < sizeof s_extensions / sizeof s_extensions[0]; e++)
    {
        FS_FileList files = FS_ListDirectoryFiles(TEXTURE_FOLDER, s_extensions[e]);
        if (files.count > 1 && files.paths)
        {
            qsort(files.paths, (size_t)files.count, sizeof files.paths[0], ComparePaths);
        }
        for (int i = 0; i < files.count; i++)
        {
            // A forward-slash path whatever the platform lists, so it equals the one the registry and scenes use.
            char path[TEXTURE_REGISTRY_PATH_MAX];
            snprintf(path, sizeof path, "%s", files.paths[i]);
            for (char *c = path; *c; c++)
            {
                *c = (*c == '\\') ? '/' : *c;
            }
            char stem[64];
            FS_FileStem(path, stem, sizeof stem);
            full = !AddEntry(path, stem) || full;
        }
        FS_FreeFileList(&files);
    }
    if (full)
    {
        LOG_WARN("Texture catalogue: more than %d textures; the extra files are not listed.\n", TEXTURE_CATALOGUE_MAX);
    }
}
int TextureCatalogue_Count(void)
{
    return s_count;
}
const char *TextureCatalogue_Path(int index)
{
    return (index >= 0 && index < s_count) ? s_entries[index].path : NULL;
}
const char *TextureCatalogue_Label(int index)
{
    return (index >= 0 && index < s_count) ? s_entries[index].label : "";
}
const char *TextureCatalogue_LabelForPath(const char *path)
{
    if (!path || path[0] == '\0')
    {
        return "none";
    }
    for (int i = 0; i < s_count; i++)
    {
        if (!strcmp(s_entries[i].path, path))
        {
            return s_entries[i].label;
        }
    }
    return path; // From outside the folder: shown as it is stored
}
