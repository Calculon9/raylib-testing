/**********************************************************************************************
*
SHADERS MODULE (implementation)
*
Asks each module that owns a shader to recompile it, and reports the result. The modules keep their own
shaders; this only ties them to the one button and key.
*
**********************************************************************************************/
#include "system/shaders.h"

#include <stdbool.h>
#include "common/log.h"            // LOG_INFO / LOG_WARN
#include "system/bloom.h"          // Bloom_ReloadShader
#include "system/custom_filter.h"  // CustomFilter_ReloadShader
#include "system/gfx2d.h"          // Gfx2d_ReloadLitSolids
#include "system/gfx3d.h"          // Gfx3d_Reload
#include "system/post_process.h"   // PostFX_ReloadShader

void Shaders_RecompileAll(void)
{
    // Each one tries on its own, so one broken file does not stop the others.
    static const struct
    {
        const char *name;
        bool (*reload)(void);
    } s_shaders[] = {
        {"post_process", PostFX_ReloadShader},
        {"lit_solid", Gfx2d_ReloadLitSolids},
        {"lit_solid3d", Gfx3d_Reload}, // The 3D view (shares lit_solid.fs)
        {"bloom", Bloom_ReloadShader},
        {"custom", CustomFilter_ReloadShader},
    };
    const int total = (int)(sizeof s_shaders / sizeof s_shaders[0]);
    int compiled = 0;
    for (int i = 0; i < total; i++)
    {
        if (s_shaders[i].reload())
        {
            compiled++;
        }
        else
        {
            LOG_WARN("Shaders: %s did not compile; its running version is kept (see the error above)\n",
                     s_shaders[i].name);
        }
    }
    LOG_INFO("Shaders: recompiled %d of %d from %s\n", compiled, total, SHADER_DIR);
}
