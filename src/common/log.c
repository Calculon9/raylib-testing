/**********************************************************************************************
*
LOG MODULE - per-call-site token-bucket rate limiting and single-line formatting
*
**********************************************************************************************/
#include "common/log.h"
#include <ctype.h>
#include <stdlib.h>
#include <time.h>

typedef struct LogLevelInfo
{
    const char *colour;
    const char *tag;
    bool show_location; // Whether "(file:line)" is printed.
    bool enabled;
    int burst;
    float rate_per_sec;
} LogLevelInfo;

// Global defaults per level (adjustable via Log_SetLevelLimits).
static LogLevelInfo level_info[LOG_LEVEL_COUNT] = {
    [LOG_LEVEL_ERROR] = { LOG_CLR_RED,    "[ERROR]", true,  true, 20, 5.0f },
    [LOG_LEVEL_WARN]  = { LOG_CLR_YELLOW, "[WARN]",  true,  true, 10, 2.0f },
    [LOG_LEVEL_INFO]  = { LOG_CLR_GREEN,  "[INFO]",  false, true, 5,  1.0f },
    // Profile: off by default (enable with RAYLIB_LOG=+profile or the LOG tab of the utility panel). Two lines a second,
    // so a modest burst is plenty.
    [LOG_LEVEL_PROFILE] = { LOG_CLR_CYAN, "[PROFILE]", false, false, 5, 5.0f },
};

// Lower-case level names, indexed by LogLevel (used by RAYLIB_LOG parsing and Log_LevelName).
static const char *const level_names[LOG_LEVEL_COUNT] = {
    [LOG_LEVEL_ERROR] = "error", [LOG_LEVEL_WARN] = "warn",
    [LOG_LEVEL_INFO] = "info",   [LOG_LEVEL_PROFILE] = "profile",
};

// Whether a level currently prints (see log.h).
bool Log_IsLevelEnabled(LogLevel level)
{
    return (unsigned)level < LOG_LEVEL_COUNT && level_info[level].enabled;
}

// Turn one level on or off, keeping its burst and rate (see log.h).
void Log_SetLevelEnabled(LogLevel level, bool enabled)
{
    if ((unsigned)level < LOG_LEVEL_COUNT)
        level_info[level].enabled = enabled;
}

// Lower-case level name (see log.h).
const char *Log_LevelName(LogLevel level)
{
    return (unsigned)level < LOG_LEVEL_COUNT ? level_names[level] : "?";
}

// Find a level by name, case-insensitively. Returns LOG_LEVEL_COUNT when the name is unknown.
static LogLevel LogLevelFromName(const char *name, size_t len)
{
    for (int i = 0; i < LOG_LEVEL_COUNT; i++)
    {
        if (strlen(level_names[i]) != len)
            continue;
        size_t k = 0;
        while (k < len && tolower((unsigned char)name[k]) == level_names[i][k])
            k++;
        if (k == len)
            return (LogLevel)i;
    }
    return LOG_LEVEL_COUNT;
}

// Parse RAYLIB_LOG (see log.h for the grammar). Walks the string token by token without allocating.
void Log_InitFromEnvironment(void)
{
    const char *spec = getenv("RAYLIB_LOG");
    if (!spec || !*spec)
        return;

    bool whitelist_started = false; // Set once a bare name has switched everything else off.
    while (*spec)
    {
        // Isolate one token between commas, trimming spaces.
        while (*spec == ',' || *spec == ' ')
            spec++;
        const char *start = spec;
        while (*spec && *spec != ',')
            spec++;
        const char *end = spec;
        while (end > start && end[-1] == ' ')
            end--;
        if (end == start)
            continue;

        // Optional sign prefix.
        char sign = 0;
        if (*start == '+' || *start == '-')
            sign = *start++;
        size_t len = (size_t)(end - start);

        if (!sign && LogLevelFromName(start, len) == LOG_LEVEL_COUNT)
        {
            // "all" / "none" apply to every level.
            bool all = len == 3 && tolower((unsigned char)start[0]) == 'a' && tolower((unsigned char)start[1]) == 'l' &&
                       tolower((unsigned char)start[2]) == 'l';
            bool none = len == 4 && tolower((unsigned char)start[0]) == 'n' && tolower((unsigned char)start[1]) == 'o' &&
                        tolower((unsigned char)start[2]) == 'n' && tolower((unsigned char)start[3]) == 'e';
            if (all || none)
                for (int i = 0; i < LOG_LEVEL_COUNT; i++)
                    level_info[i].enabled = all;
            continue;
        }

        LogLevel level = LogLevelFromName(start, len);
        if (level == LOG_LEVEL_COUNT)
            continue; // Unknown name: ignored.
        if (!sign && !whitelist_started)
        {
            // First bare name: start from nothing so the list reads as "only these".
            whitelist_started = true;
            for (int i = 0; i < LOG_LEVEL_COUNT; i++)
                level_info[i].enabled = false;
        }
        level_info[level].enabled = sign != '-';
    }
}

// Set a level's global defaults (see log.h).
void Log_SetLevelLimits(LogLevel level, bool enabled, int burst, float rate_per_sec)
{
    if ((unsigned)level >= LOG_LEVEL_COUNT)
        return;
    level_info[level].enabled = enabled;
    level_info[level].burst = burst < 0 ? 0 : burst;
    level_info[level].rate_per_sec = rate_per_sec < 0.0f ? 0.0f : rate_per_sec;
}

// Token bucket: a site starts with `burst` tokens, each message spends one, and tokens refill at
// rate_per_sec up to `burst`. With no token the call is dropped and counted; the next message that
// does log reports the count (a final run of dropped calls is never reported if the site never fires
// again; accepted, to avoid a global registry). The decision is pure: time is passed in.
bool Log_LimiterAllow(LogSite *site, int burst, float rate_per_sec, double now,
                      unsigned *suppressed_out, double *window_out)
{
    *suppressed_out = 0;
    *window_out = 0.0;
    if (burst <= 0)
        return false;

    if (!site->started)
    {
        site->started = true;
        site->tokens = burst;
    }
    else
    {
        double elapsed = now - site->last_time;
        if (elapsed < 0.0)
            elapsed = 0.0; // Clock went backwards: no refill.
        site->tokens += elapsed * rate_per_sec;
        if (site->tokens > burst)
            site->tokens = burst;
    }
    site->last_time = now;

    if (site->tokens < 1.0)
    {
        if (site->suppressed == 0)
            site->suppressed_since = now;
        site->suppressed++;
        return false;
    }

    site->tokens -= 1.0;
    if (site->suppressed > 0)
    {
        *suppressed_out = site->suppressed;
        double window = now - site->suppressed_since;
        *window_out = window > 0.0 ? window : 0.0;
        site->suppressed = 0;
    }
    return true;
}

// Current wall-clock time in seconds from the C11 standard clock. Works before InitWindow and on every
// platform (clock() is CPU time on POSIX; raylib's GetTime needs a window).
static double LogNow(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) == 0)
        return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

size_t LogFormatLine(char *buf, size_t size, const char *colour, const char *tag, const char *file, int line,
                     const char *note, const char *fmt, va_list args)
{
    static const char reset[] = LOG_CLR_RESET;
    // Space held back for the tail: note, reset code, '\n' and the terminating NUL.
    const size_t note_len = note ? strlen(note) : 0;
    const size_t tail = note_len + sizeof(reset) - 1 + 2;
    if (!buf || size <= tail)
        return 0;

    // Prefix (colour, tag and optional source location). snprintf reports the untruncated length, so clamp it.
    int n = file ? snprintf(buf, size - tail, "%s%s (%s:%d) ", colour, tag, file, line)
                 : snprintf(buf, size - tail, "%s%s ", colour, tag);
    size_t pos = n < 0 ? 0 : (size_t)n;
    if (pos > size - tail - 1)
        pos = size - tail - 1;

    // The caller's message, formatted into whatever room is left before the tail.
    n = vsnprintf(buf + pos, size - tail - pos, fmt, args);
    if (n > 0)
    {
        size_t room = size - tail - pos - 1; // Characters that fit, excluding the NUL.
        size_t len = (size_t)n < room ? (size_t)n : room;
        pos += len;
        // Drop one trailing newline so the single appended '\n' is the only one.
        if (buf[pos - 1] == '\n')
            pos--;
    }

    // Tail: optional note, colour reset, then the one newline.
    if (note_len)
    {
        memcpy(buf + pos, note, note_len);
        pos += note_len;
    }
    memcpy(buf + pos, reset, sizeof(reset) - 1);
    pos += sizeof(reset) - 1;
    buf[pos++] = '\n';
    buf[pos] = '\0';
    return pos;
}

// Output stream for a level: problems go to stderr, informational and profile output to stdout.
static FILE *LogStream(LogLevel level)
{
    return (level == LOG_LEVEL_INFO || level == LOG_LEVEL_PROFILE) ? stdout : stderr;
}

// Rate-limit then write one line (see log.h).
void Log_Write(LogSite *site, LogLevel level, int burst, float rate_per_sec, const char *file, int line,
               const char *fmt, ...)
{
    const LogLevelInfo *info = &level_info[level];
    if (!info->enabled || info->burst <= 0)
        return;
    if (burst < 0)
    {
        burst = info->burst;
        rate_per_sec = info->rate_per_sec;
    }

    unsigned suppressed;
    double window;
    if (!Log_LimiterAllow(site, burst, rate_per_sec, LogNow(), &suppressed, &window))
        return;

    char note[64] = "";
    if (suppressed)
        snprintf(note, sizeof(note), " (suppressed %u similar in the last %.1f s)", suppressed, window);

    char buf[LOG_LINE_CAPACITY];
    va_list args;
    va_start(args, fmt);
    LogFormatLine(buf, sizeof(buf), info->colour, info->tag, info->show_location ? file : NULL, line, note, fmt, args);
    va_end(args);
    fputs(buf, LogStream(level));
}

// Forward another library's message with no rate limiting (see log.h).
void Log_WriteForwarded(LogLevel level, const char *fmt, va_list args)
{
    if (!Log_IsLevelEnabled(level))
        return;
    const LogLevelInfo *info = &level_info[level];
    char buf[LOG_LINE_CAPACITY];
    LogFormatLine(buf, sizeof(buf), info->colour, info->tag, NULL, 0, "", fmt, args);
    fputs(buf, LogStream(level));
}
