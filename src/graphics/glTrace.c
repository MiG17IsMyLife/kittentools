#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include "glTrace.h"
#include "../log/log.h"

typedef struct {
    GlTraceRing ring;
    uint32_t thread;
    uint32_t drawFramebuffer;
    uint32_t texture;
} ThreadTrace;

#define MAX_TRACED_THREADS 64

static volatile LONG g_enabled;
static DWORD g_tlsIndex = TLS_OUT_OF_INDEXES;
static uint64_t g_ticksPerSecond;
/* Filled in order and never emptied, so the crash handler can read it
 * without the lock. */
static ThreadTrace *g_threads[MAX_TRACED_THREADS];
static volatile LONG g_threadCount;
static SRWLOCK g_threadsLock = SRWLOCK_INIT;

void glTrace_enable(void)
{
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g_ticksPerSecond = (uint64_t)frequency.QuadPart;
    g_tlsIndex = TlsAlloc();
    if (g_tlsIndex == TLS_OUT_OF_INDEXES)
    {
        log_warn(plfGUI, "GL trace: no thread slot left, nothing is recorded");
        return;
    }
    InterlockedExchange(&g_enabled, 1);
    log_info(plfGUI, "GL trace: the last %d framebuffer, texture and fence operations of each thread "
                     "are written to crash_stacktrace.log on a crash", GL_TRACE_RING_SIZE);
}

/* This thread's records, made on its first use. NULL while the trace is off
 * or once MAX_TRACED_THREADS threads have records. */
static ThreadTrace *thread_trace(void)
{
    if (!g_enabled)
        return NULL;
    ThreadTrace *trace = TlsGetValue(g_tlsIndex);
    if (trace)
        return trace;

    AcquireSRWLockExclusive(&g_threadsLock);
    if (g_threadCount < MAX_TRACED_THREADS)
    {
        trace = calloc(1, sizeof(*trace));
        if (trace)
        {
            trace->thread = GetCurrentThreadId();
            g_threads[g_threadCount] = trace;
            InterlockedIncrement(&g_threadCount);
            TlsSetValue(g_tlsIndex, trace);
        }
    }
    ReleaseSRWLockExclusive(&g_threadsLock);
    return trace;
}

void glTrace_record(GlTraceOp op, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    ThreadTrace *trace = thread_trace();
    if (!trace)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    GlTraceEntry entry = {
        .ticks = (uint64_t)now.QuadPart,
        .thread = trace->thread,
        .context = (uint32_t)(uintptr_t)wglGetCurrentContext(),
        .op = op,
        .args = {a, b, c, d},
    };
    glTraceRing_add(&trace->ring, &entry);
}

void glTrace_noteDrawFramebuffer(uint32_t framebuffer)
{
    ThreadTrace *trace = thread_trace();
    if (trace)
        trace->drawFramebuffer = framebuffer;
}

void glTrace_noteTexture(uint32_t texture)
{
    ThreadTrace *trace = thread_trace();
    if (trace)
        trace->texture = texture;
}

uint32_t glTrace_drawFramebuffer(void)
{
    ThreadTrace *trace = thread_trace();
    return trace ? trace->drawFramebuffer : 0;
}

uint32_t glTrace_texture(void)
{
    ThreadTrace *trace = thread_trace();
    return trace ? trace->texture : 0;
}

void glTrace_write(FILE *out)
{
    if (!g_enabled)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    LONG threads = g_threadCount;
    GlTraceEntry *entries = malloc((size_t)threads * GL_TRACE_RING_SIZE * sizeof(*entries));
    if (!entries)
    {
        fprintf(out, "GL trace: no memory to write it\n");
        return;
    }
    size_t count = 0;
    for (LONG i = 0; i < threads; i++)
        count += glTraceRing_copy(&g_threads[i]->ring, entries + count);
    glTrace_sortByTime(entries, count);

    fprintf(out, "========== GL TRACE (%u records of %ld threads, time before the crash) ==========\n",
            (unsigned)count, threads);
    for (size_t i = 0; i < count; i++)
    {
        char line[256];
        glTrace_formatEntry(line, sizeof(line), &entries[i], (uint64_t)now.QuadPart, g_ticksPerSecond);
        fprintf(out, "%s\n", line);
    }
    fprintf(out, "========================================\n");
    free(entries);
}
