/**********************************************************************************************
*
FLUID CATALOGUE MODULE (implementation)
*
Enumerates fluids/ (its .json files) once at boot (sorted by path, so the indices are the same every run) and keeps each fluid as a
value struct in a file-local LArray; a fluid owns no further memory, so disposal is one ClearLArray. See the header for
the file format.
*
**********************************************************************************************/
#include "entities/fluid_catalogue.h"
#include <stdlib.h> // qsort
#include <string.h>
#include "cJSON.h"
#include "collections/linear_array.h"
#include "entities/prefab_json.h"     // ReadPrefabFloatMember (the same number rules as prefabs)
#include "filesystem/filesystem.h"    // FS_ListDirectoryFiles / FS_FileStem / FS_ReadFileText
#include "persistence/scene_json.h"   // SceneJson_Colour

static LArray g_fluids = {0};
static bool g_initialised = false;

// Read one fluid from the parsed file `root` into `out` (the name is set by the caller). False when a value is missing,
// out of range or not a number.
static bool FluidType_Decode(const cJSON *root, FluidType *out)
{
    if (!cJSON_IsObject(root))
    {
        return false;
    }
    FluidType fluid = {.density = 1.0f, .viscosity = 1.0e-3f, .colour = {64, 128, 220, 160}, .specific_heat = 4180.0f};
    if (!ReadPrefabFloatMember(root, "density", 1.0e-6, FLUID_MAX_DENSITY, &fluid.density))
    {
        return false;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "viscosity") &&
        !ReadPrefabFloatMember(root, "viscosity", 0.0, FLUID_MAX_VISCOSITY, &fluid.viscosity))
    {
        return false;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "damage_per_second") &&
        !ReadPrefabFloatMember(root, "damage_per_second", 0.0, FLUID_MAX_DAMAGE, &fluid.damage_per_second))
    {
        return false;
    }
    // Optional: the heat it takes to warm (default water's) and what it gives off reacting (default none).
    if ((cJSON_GetObjectItemCaseSensitive(root, "specific_heat") &&
         !ReadPrefabFloatMember(root, "specific_heat", 1.0, FLUID_MAX_SPECIFIC_HEAT, &fluid.specific_heat)) ||
        (cJSON_GetObjectItemCaseSensitive(root, "heat") && !ReadPrefabFloatMember(root, "heat", 0.0, FLUID_MAX_HEAT, &fluid.heat)))
    {
        return false;
    }
    if (!SceneJson_Colour(root, "colour", &fluid.colour, fluid.colour))
    {
        return false;
    }
    *out = fluid;
    return true;
}

// Load and decode the fluid file at `path`. False (with a warning) when it cannot be read or is malformed.
static bool FluidType_LoadFile(const char *path, FluidType *out)
{
    char *text = FS_ReadFileText(path);
    if (!text)
    {
        LOG_WARN("Cannot read fluid definition: %s\n", path);
        return false;
    }
    cJSON *root = cJSON_Parse(text);
    const bool ok = FluidType_Decode(root, out);
    cJSON_Delete(root);
    FS_FreeFileText(text);
    if (!ok)
    {
        LOG_WARN("Invalid fluid definition: %s\n", path);
    }
    return ok;
}

// qsort order of the enumerated paths (readdir's order is not guaranteed).
static int ComparePaths(const void *left, const void *right)
{
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

void InitFluidCatalogue(void)
{
    if (g_initialised)
    {
        return;
    }
    g_fluids = MakeLArray(4, sizeof(FluidType));
    FS_FileList files = FS_ListDirectoryFiles("fluids", ".json");
    if (files.count > 1 && files.paths)
    {
        qsort(files.paths, (size_t)files.count, sizeof(files.paths[0]), ComparePaths);
    }
    for (int i = 0; i < files.count; i++)
    {
        FluidType fluid = {0};
        if (FluidType_LoadFile(files.paths[i], &fluid))
        {
            FS_FileStem(files.paths[i], fluid.name, sizeof(fluid.name));
            LArray_Push(&g_fluids, &fluid);
        }
    }
    FS_FreeFileList(&files);
    g_initialised = true;
}

void DisposeFluidCatalogue(void)
{
    if (!g_initialised)
    {
        return;
    }
    ClearLArray(&g_fluids); // A value LArray: frees its buffer, the struct stays
    g_fluids = (LArray){0};
    g_initialised = false;
}

int FluidCatalogue_Count(void)
{
    return g_initialised ? g_fluids.count : 0;
}

const FluidType *FluidCatalogue_Get(int index)
{
    return (index >= 0 && index < FluidCatalogue_Count()) ? (const FluidType *)LArray_Get(&g_fluids, index) : NULL;
}

bool FluidCatalogue_IndexFromName(const char *name, int *out_index)
{
    for (int i = 0; name && i < FluidCatalogue_Count(); i++)
    {
        if (!strcmp(FluidCatalogue_Get(i)->name, name))
        {
            *out_index = i;
            return true;
        }
    }
    return false;
}
