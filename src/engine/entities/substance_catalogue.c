/**********************************************************************************************
*
SUBSTANCE CATALOGUE MODULE (implementation)
*
Enumerates substances/ (its .json files) at boot and again on each refresh (sorted by path, so the indices are the same
every run) and keeps each preset as a value struct in a file-local LArray; a preset owns no further memory, so disposal
is one ClearLArray. See the header for the file format.
*
**********************************************************************************************/
#include "entities/substance_catalogue.h"
#include <stdlib.h> // qsort
#include <string.h>
#include "cJSON.h"
#include "collections/linear_array.h"
#include "entities/prefab_json.h"  // ReadPrefabFloatMember (the same number rules as prefabs)
#include "filesystem/filesystem.h" // FS_ListDirectoryFiles / FS_FileStem / FS_ReadFileText
static LArray g_presets = {0};
static bool g_initialised = false;
// The widest range a preset file's number may have before Substance_IsValid judges the whole substance.
#define SUBSTANCE_FILE_MAX_VALUE 1.0e9
// Read one preset's values from the parsed file `root` into `out` (the name is set by the caller). Each key is
// optional (a missing one keeps the default). False when a value is not a number or the substance is not valid.
static bool SubstancePreset_Decode(const cJSON *root, Substance *out)
{
    if (!cJSON_IsObject(root))
    {
        return false;
    }
    Substance substance = Substance_Default();
    const struct
    {
        const char *key;
        float *field;
    } keys[] = {{"density", &substance.density},         {"hardness", &substance.hardness},
                {"brittleness", &substance.brittleness}, {"cohesion", &substance.cohesion},
                {"melting_point", &substance.melting_point}, {"variation", &substance.variation},
                {"grip", &substance.grip},               {"bounce", &substance.bounce}};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
    {
        if (cJSON_GetObjectItemCaseSensitive(root, keys[i].key) &&
            !ReadPrefabFloatMember(root, keys[i].key, 0.0, SUBSTANCE_FILE_MAX_VALUE, keys[i].field))
        {
            return false;
        }
    }
    if (!Substance_IsValid(&substance))
    {
        return false;
    }
    *out = substance;
    return true;
}
// Load and decode the preset file at `path`. False (with a warning) when it cannot be read or is malformed.
static bool SubstancePreset_LoadFile(const char *path, Substance *out)
{
    char *text = FS_ReadFileText(path);
    if (!text)
    {
        LOG_WARN("Cannot read substance preset: %s\n", path);
        return false;
    }
    cJSON *root = cJSON_Parse(text);
    const bool ok = SubstancePreset_Decode(root, out);
    cJSON_Delete(root);
    FS_FreeFileText(text);
    if (!ok)
    {
        LOG_WARN("Invalid substance preset: %s\n", path);
    }
    return ok;
}
// qsort order of the enumerated paths (readdir's order is not guaranteed).
static int ComparePaths(const void *left, const void *right)
{
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}
void InitSubstanceCatalogue(void)
{
    if (g_initialised)
    {
        return;
    }
    g_presets = MakeLArray(8, sizeof(SubstancePreset));
    FS_FileList files = FS_ListDirectoryFiles("substances", ".json");
    if (files.count > 1 && files.paths)
    {
        qsort(files.paths, (size_t)files.count, sizeof(files.paths[0]), ComparePaths);
    }
    for (int i = 0; i < files.count; i++)
    {
        SubstancePreset preset = {0};
        if (SubstancePreset_LoadFile(files.paths[i], &preset.substance))
        {
            FS_FileStem(files.paths[i], preset.name, sizeof(preset.name));
            LArray_Push(&g_presets, &preset);
        }
    }
    FS_FreeFileList(&files);
    g_initialised = true;
}
void DisposeSubstanceCatalogue(void)
{
    if (!g_initialised)
    {
        return;
    }
    ClearLArray(&g_presets); // A value LArray: frees its buffer, the struct stays
    g_presets = (LArray){0};
    g_initialised = false;
}
void SubstanceCatalogue_Refresh(void)
{
    DisposeSubstanceCatalogue();
    InitSubstanceCatalogue();
}
int SubstanceCatalogue_Count(void)
{
    return g_initialised ? g_presets.count : 0;
}
const SubstancePreset *SubstanceCatalogue_Get(int index)
{
    return (index >= 0 && index < SubstanceCatalogue_Count()) ? (const SubstancePreset *)LArray_Get(&g_presets, index)
                                                              : NULL;
}
const SubstancePreset *SubstanceCatalogue_Find(const char *name)
{
    for (int i = 0; name && i < SubstanceCatalogue_Count(); i++)
    {
        const SubstancePreset *preset = SubstanceCatalogue_Get(i);
        if (!strcmp(preset->name, name))
        {
            return preset;
        }
    }
    return NULL;
}
const char *SubstanceCatalogue_NameOf(const Substance *substance)
{
    for (int i = 0; substance && i < SubstanceCatalogue_Count(); i++)
    {
        const SubstancePreset *preset = SubstanceCatalogue_Get(i);
        // Substance is eight floats with no padding, so equal values are equal bytes.
        if (!memcmp(&preset->substance, substance, sizeof *substance))
        {
            return preset->name;
        }
    }
    return NULL;
}
