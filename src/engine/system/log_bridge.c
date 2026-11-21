// Bridge from raylib's TraceLog to the project's log levels (see include/system/log_bridge.h).
// NOTE: deliberately does not include common/common.h. It defines LOG_INFO as a function-like macro, which
// raylib's TraceLogLevel enum value of the same name must not collide with.
#include "system/log_bridge.h"
#include "common/log.h"
#include "raylib.h"

// raylib calls this for every TraceLog message that passes its own level filter. Maps raylib's levels onto
// ours: warnings and errors keep their level, everything else (info, debug, trace) becomes info.
static void RaylibTraceLogCallback(int raylib_level, const char *text, va_list args)
{
    LogLevel level = LOG_LEVEL_INFO;
    if (raylib_level == LOG_WARNING)
        level = LOG_LEVEL_WARN;
    else if (raylib_level == LOG_ERROR || raylib_level == LOG_FATAL)
        level = LOG_LEVEL_ERROR;
    Log_WriteForwarded(level, text, args);
}

// Install the callback (see header).
void LogBridge_Install(void)
{
    SetTraceLogCallback(RaylibTraceLogCallback);
}
