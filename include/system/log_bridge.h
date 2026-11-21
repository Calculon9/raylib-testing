// Routes raylib's own TraceLog output (init banners, asset loads, GL warnings) through the LOG_* levels so
// RAYLIB_LOG and Log_SetLevelEnabled control it too.
#ifndef LOG_BRIDGE_H
#define LOG_BRIDGE_H

// Install the raylib TraceLog callback. Call once at the start of main, before InitWindow.
void LogBridge_Install(void);

#endif // LOG_BRIDGE_H
