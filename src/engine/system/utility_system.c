#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#include "system/utility_system.h"
#include "system/systems.h"
#include "memory/cmemory.h"

//----------------------------------------------------------------------------------
// Global Variables Definition (local to this module)
//----------------------------------------------------------------------------------
//double memory_allocated = {0};

//float fps = {0};


void UpdateFrameCounter(FrameCounter *fc) {
    double current_time = GetPreciseTime(); // Or OS-specific high-res timer
    fc->delta_time = (float)(current_time - fc->last_time);
    fc->last_time = current_time;

    // Method 1: Instant FPS
    fc->fps = 1.0f / fc->delta_time;

    // Method 2: Averaged FPS (Updates once per second for readability)
    fc->timer += fc->delta_time;
    fc->frame_count_this_second++;

    if (fc->timer >= 1.0) {
        fc->frame_count_this_second = 0;
        fc->timer = 0.0;
    }
    fc->total_frames++;
}

FrameCounter InitFrameCounter()
{
    FrameCounter fc = {0};
    fc.last_time = GetPreciseTime();

    return fc;
}

double GetPreciseTime()
{
    struct timespec ts;
    // TIME_UTC is the standard base for "now"
    timespec_get(&ts, TIME_UTC);

    // Convert seconds and nanoseconds into a single double
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

// Utility function to get current memory allocated in bytes
size_t GetCurrentMemoryAllocated()
{
    return CurrBytesAllocated();
}

