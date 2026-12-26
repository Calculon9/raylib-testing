// Test for common/log.h + src/common/log.c (line formatting and rate limiting).
// Built and run by CMake/CTest (tests/CMakeLists.txt, target test_log_format; see tools/run_tests.ps1).
#include <stdarg.h>
#include <math.h>
#include "common/log.h"

static int g_ok = 1;

static void Expect(const char *name, int cond)
{
    printf("%-34s %s\n", name, cond ? "PASS" : "FAIL");
    g_ok &= cond;
}

// Varargs shim so each case can pass a format and arguments.
static size_t Fmt(char *buf, size_t size, const char *note, const char *fmt, ...) LOG_PRINTF_CHECK(4, 5);
static size_t Fmt(char *buf, size_t size, const char *note, const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    size_t n = LogFormatLine(buf, size, LOG_CLR_RED, "[ERROR]", "f.c", 7, note, fmt, a);
    va_end(a);
    return n;
}

// A line passes if it ends in exactly one '\n', has no other '\n', and strlen matches the return value.
static void CheckLine(const char *name, const char *buf, size_t n)
{
    size_t len = strlen(buf);
    int newlines = 0;
    for (size_t i = 0; i < len; i++)
        newlines += buf[i] == '\n';
    Expect(name, len == n && newlines == 1 && buf[len - 1] == '\n');
}

// Calls the limiter and returns whether it allowed, with the reported suppressed count.
static bool Try(LogSite *s, int burst, float rate, double now, unsigned *sup)
{
    double w;
    return Log_LimiterAllow(s, burst, rate, now, sup, &w);
}

int main(void)
{
    char buf[LOG_LINE_CAPACITY];
    char big[3000];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    unsigned sup;
    double win;

    // --- Formatting: exactly one newline ---
    CheckLine("ends in newline", buf, Fmt(buf, sizeof(buf), NULL, "hello\n"));
    CheckLine("no newline", buf, Fmt(buf, sizeof(buf), NULL, "hello"));
    CheckLine("empty", buf, Fmt(buf, sizeof(buf), NULL, "%s", ""));
    CheckLine("longer than buffer", buf, Fmt(buf, sizeof(buf), NULL, "%s", big));
    CheckLine("long + trailing nl", buf, Fmt(buf, sizeof(buf), NULL, "%s\n", big));
    CheckLine("with arguments", buf, Fmt(buf, sizeof(buf), NULL, "cell %d id %s\n", 42, "abc"));
    CheckLine("tiny buffer", buf, Fmt(buf, 16 + 8, NULL, "%s", big));
    CheckLine("note + long message", buf, Fmt(buf, sizeof(buf), " (note)", "%s", big));
    Fmt(buf, sizeof(buf), NULL, "hi\n");
    Expect("exact text", strcmp(buf, LOG_CLR_RED "[ERROR] (f.c:7) hi" LOG_CLR_RESET "\n") == 0);
    Fmt(buf, sizeof(buf), " (n)", "hi\n");
    Expect("exact text with note", strcmp(buf, LOG_CLR_RED "[ERROR] (f.c:7) hi (n)" LOG_CLR_RESET "\n") == 0);

    // --- Limiter ---
    { // burst passes then blocks
        LogSite s = {0};
        int allowed = 0;
        for (int i = 0; i < 10; i++)
            allowed += Try(&s, 3, 1.0f, 100.0, &sup);
        Expect("burst passes then blocks", allowed == 3);
    }
    { // refill at the configured rate (2/s: 0.5 s gives one token)
        LogSite s = {0};
        for (int i = 0; i < 3; i++) Try(&s, 3, 2.0f, 100.0, &sup);
        Expect("empty before refill", !Try(&s, 3, 2.0f, 100.2, &sup)); // 0.4 tokens
        Expect("refill after 0.5 s", Try(&s, 3, 2.0f, 100.5, &sup));
        Expect("only one token refilled", !Try(&s, 3, 2.0f, 100.5, &sup));
    }
    { // refill capped at burst
        LogSite s = {0};
        for (int i = 0; i < 3; i++) Try(&s, 3, 2.0f, 100.0, &sup);
        int allowed = 0;
        for (int i = 0; i < 10; i++)
            allowed += Try(&s, 3, 2.0f, 200.0, &sup);
        Expect("refill capped at burst", allowed == 3);
    }
    { // suppressed count reported once then reset
        LogSite s = {0};
        Try(&s, 1, 1.0f, 10.0, &sup);
        Try(&s, 1, 1.0f, 10.1, &sup);
        Try(&s, 1, 1.0f, 10.2, &sup);
        Try(&s, 1, 1.0f, 10.3, &sup);
        bool a = Log_LimiterAllow(&s, 1, 1.0f, 11.3, &sup, &win);
        Expect("suppressed count reported", a && sup == 3 && fabs(win - 1.2) < 1e-9);
        Try(&s, 1, 1.0f, 11.3, &sup); // dropped
        bool b = Log_LimiterAllow(&s, 1, 1.0f, 12.5, &sup, &win);
        Expect("count was 1 next time (reset)", b && sup == 1);
        bool c = Log_LimiterAllow(&s, 1, 1.0f, 13.6, &sup, &win);
        Expect("count 0 when none dropped", c && sup == 0);
    }
    { // rate 0: only the burst
        LogSite s = {0};
        int allowed = 0;
        for (int i = 0; i < 5; i++)
            allowed += Try(&s, 2, 0.0f, 100.0 + i * 1000.0, &sup);
        Expect("rate 0 is burst only", allowed == 2);
    }
    { // burst 0 blocks
        LogSite s = {0};
        Expect("burst 0 blocks", !Try(&s, 0, 5.0f, 1.0, &sup));
    }
    { // two sites independent
        LogSite a = {0}, b = {0};
        Try(&a, 1, 0.0f, 1.0, &sup);
        Expect("site A exhausted", !Try(&a, 1, 0.0f, 1.0, &sup));
        Expect("site B unaffected", Try(&b, 1, 0.0f, 1.0, &sup));
    }
    { // clock going backwards: zero elapsed, then refill measured from the new time
        LogSite s = {0};
        Try(&s, 1, 1.0f, 100.0, &sup);
        Expect("backwards clock gives no refill", !Try(&s, 1, 1.0f, 50.0, &sup));
        Expect("refill resumes from new time", Try(&s, 1, 1.0f, 51.0, &sup));
    }

    // --- Disabled level (via the public setter and Log_Write) ---
    {
        LogSite s = {0};
        FILE *old = stderr;
        (void)old;
        Log_SetLevelLimits(LOG_LEVEL_WARN, false, 10, 2.0f);
        Log_Write(&s, LOG_LEVEL_WARN, LOG_USE_DEFAULT, 0.0f, "f.c", 1, "should not print");
        Expect("disabled level leaves site untouched", !s.started);
        Log_SetLevelLimits(LOG_LEVEL_WARN, true, 0, 2.0f);
        Log_Write(&s, LOG_LEVEL_WARN, LOG_USE_DEFAULT, 0.0f, "f.c", 1, "should not print");
        Expect("burst 0 level leaves site untouched", !s.started);
        Log_SetLevelLimits(LOG_LEVEL_WARN, true, 10, 2.0f);
        Log_Write(&s, LOG_LEVEL_WARN, 1, 0.0f, "f.c", 1, "override prints once");
        Log_Write(&s, LOG_LEVEL_WARN, 1, 0.0f, "f.c", 1, "override must NOT print");
        Expect("override consumed, second blocked", s.suppressed == 1);
    }

    return g_ok ? 0 : 1;
}
