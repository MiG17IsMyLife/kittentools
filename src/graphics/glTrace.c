#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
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

#define SNAPSHOT_FRAMES 24
#define SNAPSHOT_STACK_WORDS 768
#define SNAPSHOT_CODE_WORDS 48

typedef struct {
    uint32_t thread;
    bool taken;
    uint32_t eip;
    uint32_t frames[SNAPSHOT_FRAMES];
    uint32_t frameCount;
    uint32_t codeWords[SNAPSHOT_CODE_WORDS];
    uint32_t codeWordCount;
} ThreadSnapshot;

static ThreadSnapshot g_snapshots[MAX_TRACED_THREADS];
static LONG g_snapshotCount;
static uint64_t g_crashTicks;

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

static bool read_word(uint32_t address, uint32_t *value)
{
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)address, value, sizeof(*value), &read) &&
           read == sizeof(*value);
}

static bool is_code(uint32_t address)
{
    MEMORY_BASIC_INFORMATION memory;
    const DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return VirtualQuery((LPCVOID)(uintptr_t)address, &memory, sizeof(memory)) && memory.State == MEM_COMMIT &&
           (memory.Protect & executable);
}

/* Uses no heap and no lock: the thread may be stopped while it holds one. */
static void snapshot_stopped_thread(HANDLE thread, ThreadSnapshot *snapshot)
{
    CONTEXT context = {.ContextFlags = CONTEXT_CONTROL};
    if (!GetThreadContext(thread, &context))
        return;
    snapshot->taken = true;
    snapshot->eip = context.Eip;

    uint32_t frame = context.Ebp, next, returnAddress;
    while (snapshot->frameCount < SNAPSHOT_FRAMES && read_word(frame, &next) && read_word(frame + 4, &returnAddress))
    {
        if (!returnAddress)
            break;
        snapshot->frames[snapshot->frameCount++] = returnAddress;
        if (next <= frame)
            break;
        frame = next;
    }

    for (uint32_t i = 0; i < SNAPSHOT_STACK_WORDS && snapshot->codeWordCount < SNAPSHOT_CODE_WORDS; i++)
    {
        uint32_t word;
        if (!read_word(context.Esp + i * 4, &word))
            break;
        if (is_code(word))
            snapshot->codeWords[snapshot->codeWordCount++] = word;
    }
}

void glTrace_snapshotOtherThreads(void)
{
    if (!g_enabled)
        return;
    memset(g_snapshots, 0, sizeof(g_snapshots));
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_crashTicks = (uint64_t)now.QuadPart;

    LONG threads = g_threadCount;
    for (LONG i = 0; i < threads; i++)
    {
        ThreadSnapshot *snapshot = &g_snapshots[i];
        snapshot->thread = g_threads[i]->thread;
        if (snapshot->thread == GetCurrentThreadId())
            continue;
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, snapshot->thread);
        if (!thread)
            continue;
        if (SuspendThread(thread) != (DWORD)-1)
        {
            snapshot_stopped_thread(thread, snapshot);
            ResumeThread(thread);
        }
        CloseHandle(thread);
    }
    g_snapshotCount = threads;
}

static void write_address(FILE *out, const char *label, uint32_t address)
{
    MEMORY_BASIC_INFORMATION memory;
    char path[MAX_PATH];
    if (VirtualQuery((LPCVOID)(uintptr_t)address, &memory, sizeof(memory)) && memory.Type == MEM_IMAGE &&
        GetModuleFileNameA((HMODULE)memory.AllocationBase, path, sizeof(path)))
    {
        const char *name = strrchr(path, '\\');
        fprintf(out, "  %s %s + 0x%x\n", label, name ? name + 1 : path,
                (unsigned)(address - (uint32_t)(uintptr_t)memory.AllocationBase));
    }
    else
        fprintf(out, "  %s 0x%08x\n", label, (unsigned)address);
}

static void write_snapshots(FILE *out)
{
    fprintf(out, "========== OTHER GL THREADS AT THE CRASH ==========\n");
    for (LONG i = 0; i < g_snapshotCount; i++)
    {
        const ThreadSnapshot *snapshot = &g_snapshots[i];
        if (snapshot->thread == GetCurrentThreadId())
            continue;
        fprintf(out, "thread %u%s\n", (unsigned)snapshot->thread, snapshot->taken ? "" : ": not read");
        if (!snapshot->taken)
            continue;
        write_address(out, "at    ", snapshot->eip);
        for (uint32_t frame = 0; frame < snapshot->frameCount; frame++)
            write_address(out, "frame ", snapshot->frames[frame]);
        /* Driver code keeps no frame pointers; some of these words are left from earlier calls. */
        for (uint32_t word = 0; word < snapshot->codeWordCount; word++)
            write_address(out, "stack ", snapshot->codeWords[word]);
    }
    fprintf(out, "========================================\n\n");
}

void glTrace_write(FILE *out)
{
    if (!g_enabled)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_snapshotCount)
    {
        now.QuadPart = (LONGLONG)g_crashTicks;
        write_snapshots(out);
    }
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
