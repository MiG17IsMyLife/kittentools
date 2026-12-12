#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "frameStall.h"
#include "../log/log.h"

static uint64_t g_thresholdTicks;   /* 0 = off */
static uint64_t g_ticksPerSecond;
static DWORD g_presenterThread;     /* 0 until the first present */
static uint64_t g_lastPresent;

/* The presenter's bucket is touched by the presenter only; the other threads
 * share theirs under the lock. */
static StallBucket g_presenter;
static StallBucket g_others;
static SRWLOCK g_othersLock = SRWLOCK_INIT;

static uint64_t now_ticks(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)now.QuadPart;
}

void frameStall_init(unsigned thresholdMs)
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerSecond = (uint64_t)frequency.QuadPart;
    g_thresholdTicks = (uint64_t)thresholdMs * g_ticksPerSecond / 1000;
    if (thresholdMs > 0)
        log_info(plfGUI, "Slow frame log: frames over %u ms are reported", thresholdMs);
}

uint64_t frameStall_begin(void)
{
    return g_thresholdTicks ? now_ticks() : 0;
}

void frameStall_end(StallKind kind, uint64_t started, uint64_t bytes, const char *name)
{
    if (started == 0)
        return;
    uint64_t ticks = now_ticks() - started;
    if (g_presenterThread != 0 && GetCurrentThreadId() == g_presenterThread)
    {
        stallBucket_add(&g_presenter, kind, ticks, bytes, name);
        return;
    }
    AcquireSRWLockExclusive(&g_othersLock);
    stallBucket_add(&g_others, kind, ticks, bytes, name);
    ReleaseSRWLockExclusive(&g_othersLock);
}

void frameStall_onPresent(void)
{
    if (!g_thresholdTicks)
        return;
    uint64_t now = now_ticks();
    if (g_presenterThread == 0)
        g_presenterThread = GetCurrentThreadId();

    uint64_t interval = g_lastPresent ? now - g_lastPresent : 0;
    AcquireSRWLockExclusive(&g_othersLock);
    StallBucket others = g_others;
    memset(&g_others, 0, sizeof(g_others));
    ReleaseSRWLockExclusive(&g_othersLock);

    if (interval > g_thresholdTicks)
    {
        char line[1024];
        frameStall_formatReport(line, sizeof(line), interval, g_ticksPerSecond, &g_presenter, &others);
        log_warn(plfGUI, "%s", line);
    }
    memset(&g_presenter, 0, sizeof(g_presenter));
    g_lastPresent = now;
}
