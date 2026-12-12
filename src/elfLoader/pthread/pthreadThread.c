// ============================================================
// pthreadThread.c - Thread Emulation 
// ============================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "pthreadEmu.h"
#include "pthreadInternal.h"
#include "../libc.h"
#include <process.h>
#include <stdlib.h>

// ============================================================
// Thread Local Storage for cancel state
// ============================================================

static DWORD s_tls_cancel_state = TLS_OUT_OF_INDEXES;
static DWORD s_tls_cancel_type = TLS_OUT_OF_INDEXES;
static DWORD s_tls_cancel_pending = TLS_OUT_OF_INDEXES;

struct ThreadCancelState {
    int state;      // ENABLE or DISABLE
    int type;       // DEFERRED or ASYNCHRONOUS
    int pending;    // Cancel request pending
};

static void InitCancelTLS() {
    if (s_tls_cancel_state == TLS_OUT_OF_INDEXES) {
        s_tls_cancel_state = TlsAlloc();
        s_tls_cancel_type = TlsAlloc();
        s_tls_cancel_pending = TlsAlloc();
    }
}

static void SetupCancelState() {
    InitCancelTLS();
    TlsSetValue(s_tls_cancel_state, (LPVOID)LINUX_PTHREAD_CANCEL_ENABLE);
    TlsSetValue(s_tls_cancel_type, (LPVOID)LINUX_PTHREAD_CANCEL_DEFERRED);
    TlsSetValue(s_tls_cancel_pending, (LPVOID)0);
}

// ============================================================
// Thread Entry Point Wrapper
// ============================================================

typedef struct ThreadStartContext {
    void* (*start_routine)(void*);
    void* arg;
    uint32_t linux_tid;
    PthreadThreadInternal* thread_info;
    void *stack_address;
    size_t stack_size;
}ThreadStartContext;

/* SysV i386 code expects ESP to be 16-byte aligned before the call, even
 * when the thread uses the Win32 stack. */
static void *__attribute__((naked, noinline))
call_on_guest_stack(void *address, size_t size, void *(*routine)(void *), void *arg)
{
    __asm__ volatile(
        "pushl %ebp\n"
        "movl %esp, %ebp\n"
        "pushl %fs:0x04\n"
        "pushl %fs:0x08\n"
        "movl 8(%ebp), %edx\n"
        "testl %edx, %edx\n"
        "jz 1f\n"
        "movl 12(%ebp), %eax\n"
        "addl %edx, %eax\n"
        "andl $-16, %eax\n"
        "movl %edx, %fs:0x08\n"
        "movl %eax, %fs:0x04\n"
        "movl %eax, %esp\n"
        "1:\n"
        "andl $-16, %esp\n"
        "subl $16, %esp\n"
        "movl 20(%ebp), %eax\n"
        "movl %eax, (%esp)\n"
        "call *16(%ebp)\n"
        "leal -8(%ebp), %esp\n"
        "popl %fs:0x08\n"
        "popl %fs:0x04\n"
        "leave\n"
        "ret\n");
}

static unsigned __stdcall ThreadEntryPoint(void* param) {
    ThreadStartContext* ctx = (ThreadStartContext*)param;

    void* (*start_routine)(void*) = ctx->start_routine;
    void* arg = ctx->arg;
    PthreadThreadInternal* thread_info = ctx->thread_info;
    void *stack_address = ctx->stack_address;
    size_t stack_size = ctx->stack_size;

    free(ctx);  // Free context

    // Setup cancel state for this thread
    SetupCancelState();

    // Call the actual thread function
    void *retval = call_on_guest_stack(stack_address, stack_size, start_routine, arg);

    // Store return value
    if (thread_info) {
        thread_info->retval = retval;
        thread_info->exited = 1;
    }

    return 0;
}

// ============================================================
// Thread Attribute Functions
// ============================================================

int pthreadEmu_pthreadAttrInit(void* attr) {
    if (!attr) return LINUX_EINVAL;

    PthreadAttrInternal* a = (PthreadAttrInternal *)calloc(1, sizeof(PthreadAttrInternal));
    a->detach_state = LINUX_PTHREAD_CREATE_JOINABLE;
    a->stack_size = 0;  // Default
    a->sched_policy = 0;
    a->sched_priority = 0;

    *(void**)attr = a;
    return 0;
}

int pthreadEmu_pthreadAttrDestroy(void* attr) {
    if (!attr) return LINUX_EINVAL;

    PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
    if (a) {
        free(a);
        *(void**)attr = NULL;
    }
    return 0;
}

int pthreadEmu_pthreadAttrSetdetachstate(void* attr, int detachstate) {
    if (!attr) return LINUX_EINVAL;

    PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
    if (!a) return LINUX_EINVAL;

    if (detachstate != LINUX_PTHREAD_CREATE_JOINABLE &&
        detachstate != LINUX_PTHREAD_CREATE_DETACHED) {
        return LINUX_EINVAL;
    }

    a->detach_state = detachstate;
    return 0;
}

int pthreadEmu_pthreadAttrGetdetachstate(const void* attr, int* detachstate) {
    if (!attr || !detachstate) return LINUX_EINVAL;

    PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
    if (!a) return LINUX_EINVAL;

    *detachstate = a->detach_state;
    return 0;
}

int pthreadEmu_pthreadAttrSetstacksize(void* attr, size_t stacksize) {
    if (!attr) return LINUX_EINVAL;

    PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
    if (!a) return LINUX_EINVAL;

    a->stack_size = stacksize;
    return 0;
}

int pthreadEmu_pthreadAttrGetstacksize(const void* attr, size_t* stacksize) {
    if (!attr || !stacksize) return LINUX_EINVAL;

    PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
    if (!a) return LINUX_EINVAL;

    *stacksize = a->stack_size;
    return 0;
}

int pthreadEmu_pthreadAttrSetstack(void *attr, void *address, size_t stacksize)
{
    PthreadAttrInternal *value = attr ? *(PthreadAttrInternal **)attr : NULL;
    if (!value || !address || stacksize < 16384 || stacksize > UINTPTR_MAX - (uintptr_t)address)
        return LINUX_EINVAL;
    value->stack_address = address;
    value->stack_size = stacksize;
    return 0;
}

int pthreadEmu_pthreadAttrSetSchedparam(void *attr, const int *priority)
{
    PthreadAttrInternal *value = attr ? *(PthreadAttrInternal **)attr : NULL;
    if (!value || !priority || *priority < 0 || *priority > 99)
        return LINUX_EINVAL;
    value->sched_priority = *priority;
    return 0;
}

int pthreadEmu_pthreadAttrGetSchedparam(const void *attr, int *priority)
{
    const PthreadAttrInternal *value = attr ? *(PthreadAttrInternal *const *)attr : NULL;
    if (!value || !priority)
        return LINUX_EINVAL;
    *priority = value->sched_priority;
    return 0;
}

int pthreadEmu_pthreadAttrSetSchedpolicy(void *attr, int policy)
{
    PthreadAttrInternal *value = attr ? *(PthreadAttrInternal **)attr : NULL;
    if (!value || policy < 0 || policy > 2)
        return LINUX_EINVAL;
    value->sched_policy = policy;
    return 0;
}

// ============================================================
// Thread Functions
// ============================================================

#define GUEST_THREAD_STACK_COMMIT (4u * 1024u * 1024u)

int pthreadEmu_pthreadCreate(void* thread, const void* attr,
                                void* (*start_routine)(void*), void* arg) {
    if (!thread || !start_routine) return LINUX_EINVAL;

    // Create thread info
    uint32_t linux_tid;
    PthreadThreadInternal* thread_info = pthreadMapper_CreateThread(&linux_tid);
    if (!thread_info) return LINUX_ENOMEM;

    // Setup context
    ThreadStartContext* ctx = (ThreadStartContext *)calloc(1, sizeof(ThreadStartContext));
    if (!ctx)
    {
        pthreadMapper_DestroyThread(linux_tid);
        return LINUX_ENOMEM;
    }
    ctx->start_routine = start_routine;
    ctx->arg = arg;
    ctx->linux_tid = linux_tid;
    ctx->thread_info = thread_info;

    thread_info->start_routine = start_routine;
    thread_info->arg = arg;

    // Get stack size from attributes
    size_t stack_size = 0;
    int detach_state = LINUX_PTHREAD_CREATE_JOINABLE;

    if (attr) {
        PthreadAttrInternal* a = *(PthreadAttrInternal**)attr;
        if (a) {
            stack_size = a->stack_size;
            detach_state = a->detach_state;
            ctx->stack_address = a->stack_address;
            ctx->stack_size = a->stack_size;
        }
    }

    thread_info->detached = (detach_state == LINUX_PTHREAD_CREATE_DETACHED);

    // Linux code has no stack probes, so commit the whole stack up front.
    if (stack_size < GUEST_THREAD_STACK_COMMIT)
        stack_size = GUEST_THREAD_STACK_COMMIT;

    // Create the thread
    unsigned thread_id;
    HANDLE handle = (HANDLE)_beginthreadex(
        NULL,                    // Security
        (unsigned)stack_size,    // Stack size
        ThreadEntryPoint,        // Entry point
        ctx,                     // Argument
        CREATE_SUSPENDED,       // Publish the thread's handle before it can run
        &thread_id               // Thread ID
    );

    if (!handle) {
        free(ctx);
        pthreadMapper_DestroyThread(linux_tid);
        return LINUX_EAGAIN;
    }

    thread_info->handle = handle;
    thread_info->win_thread_id = thread_id;

    // Register Windows TID -> Linux TID mapping
    // (done internally in mapper)

    // Return Linux thread ID to caller
    *(uint32_t*)thread = linux_tid;
    ResumeThread(handle);

    return 0;
}

static int join_thread(uint32_t thread, void **retval, DWORD timeout)
{
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(thread);
    if (!thread_info) {
        return LINUX_ESRCH;
    }

    if (thread_info->detached) {
        return LINUX_EINVAL;
    }

    // Check for self-join
    if (GetCurrentThreadId() == thread_info->win_thread_id) {
        return LINUX_EDEADLK;
    }

    // Wait for thread to exit
    DWORD result = WaitForSingleObject(thread_info->handle, timeout);
    if (result == WAIT_TIMEOUT)
        return LINUX_EBUSY;
    if (result != WAIT_OBJECT_0) {
        return LINUX_EINVAL;
    }

    // Get return value
    if (retval) {
        *retval = thread_info->retval;
    }

    // Cleanup
    pthreadMapper_DestroyThread(thread);

    return 0;
}

int pthreadEmu_pthreadJoin(uint32_t thread, void **retval)
{
    return join_thread(thread, retval, INFINITE);
}

int pthreadEmu_pthreadTryjoin(uint32_t thread, void **retval)
{
    return join_thread(thread, retval, 0);
}

/* Waits until a time of the guest's clock (CLOCK_REALTIME). */
int pthreadEmu_pthreadTimedjoin(uint32_t thread, void **retval, const struct linux_timespec *until)
{
    if (!until || until->tv_nsec < 0 || until->tv_nsec >= 1000000000)
        return LINUX_EINVAL;

    FILETIME fileTime;
    GetSystemTimeAsFileTime(&fileTime);
    /* 100 ns since 1601, to milliseconds since 1970, on the guest's clock. */
    int64_t now = (int64_t)((((uint64_t)fileTime.dwHighDateTime << 32) | fileTime.dwLowDateTime) / 10000)
                  - INT64_C(11644473600000) + (int64_t)libc_wall_clock_offset() * 1000;
    int64_t wait = (int64_t)until->tv_sec * 1000 + until->tv_nsec / 1000000 - now;
    if (wait < 0)
        wait = 0;
    if (wait >= INFINITE)
        wait = INFINITE - 1;

    int result = join_thread(thread, retval, (DWORD)wait);
    return result == LINUX_EBUSY ? LINUX_ETIMEDOUT : result;
}

/* Accepted, and not applied: a thread made with this attribute runs on any processor.
 * pthread_setaffinity_np on the running thread is applied. */
int pthreadEmu_pthreadAttrSetaffinity(void *attr, size_t size, const uint8_t *cpuSet)
{
    if (!attr || !cpuSet || !size)
        return LINUX_EINVAL;
    return 0;
}

int pthreadEmu_pthreadDetach(uint32_t thread) {
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(thread);
    if (!thread_info) {
        return LINUX_ESRCH;
    }

    if (thread_info->detached) {
        return LINUX_EINVAL;  // Already detached
    }

    thread_info->detached = 1;

    // If thread already exited, clean up now
    if (thread_info->exited) {
        pthreadMapper_DestroyThread(thread);
    }

    return 0;
}

void pthreadEmu_pthreadExit(void* retval) {
    uint32_t linux_tid = pthreadMapper_GetCurrentLinuxTid();
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(linux_tid);

    if (thread_info) {
        thread_info->retval = retval;
        thread_info->exited = 1;

        // If detached, clean up
        if (thread_info->detached) {
            pthreadMapper_DestroyThread(linux_tid);
        }
    }

    _endthreadex(0);
}

uint32_t pthreadEmu_pthreadSelf(void) {
    return pthreadMapper_GetCurrentLinuxTid();
}

int pthreadEmu_pthreadEqual(uint32_t t1, uint32_t t2) {
    return (t1 == t2) ? 1 : 0;
}

// ============================================================
// Thread Cancel Functions (Limited Support)
// ============================================================

int pthreadEmu_pthreadCancel(uint32_t thread) {
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(thread);
    if (!thread_info) {
        return LINUX_ESRCH;
    }

    // Set cancel pending flag
    // Note: This is a simplified implementation
    // Full implementation would require more complex handling

    // For now, just return success without actually canceling
    // Real cancellation is very difficult to implement safely on Windows
    return 0;
}

int pthreadEmu_pthreadSetcancelstate(int state, int* oldstate) {
    InitCancelTLS();

    if (state != LINUX_PTHREAD_CANCEL_ENABLE &&
        state != LINUX_PTHREAD_CANCEL_DISABLE) {
        return LINUX_EINVAL;
    }

    if (oldstate) {
        *oldstate = (int)(intptr_t)TlsGetValue(s_tls_cancel_state);
    }

    TlsSetValue(s_tls_cancel_state, (LPVOID)(intptr_t)state);
    return 0;
}

int pthreadEmu_pthreadSetcanceltype(int type, int* oldtype) {
    InitCancelTLS();

    if (type != LINUX_PTHREAD_CANCEL_DEFERRED &&
        type != LINUX_PTHREAD_CANCEL_ASYNCHRONOUS) {
        return LINUX_EINVAL;
    }

    if (oldtype) {
        *oldtype = (int)(intptr_t)TlsGetValue(s_tls_cancel_type);
    }

    TlsSetValue(s_tls_cancel_type, (LPVOID)(intptr_t)type);
    return 0;
}

void pthreadEmu_pthreadTestcancel(void) {
    InitCancelTLS();

    int state = (int)(intptr_t)TlsGetValue(s_tls_cancel_state);
    int pending = (int)(intptr_t)TlsGetValue(s_tls_cancel_pending);

    if (state == LINUX_PTHREAD_CANCEL_ENABLE && pending) {
        // Cancel was requested and we're at a cancellation point
        pthreadEmu_pthreadExit((void*)-1);  // PTHREAD_CANCELED
    }
}

// ============================================================
// Scheduling Functions (Limited Support)
// ============================================================

int pthreadEmu_pthreadSetSchedparam(uint32_t thread, int policy, const void* param) {
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(thread);
    if (!thread_info) {
        return LINUX_ESRCH;
    }

    // Windows thread priority mapping is approximate
    // For now, accept but mostly ignore
    return 0;
}

int pthreadEmu_pthreadGetSchedparam(uint32_t thread, int* policy, void* param) {
    PthreadThreadInternal* thread_info = pthreadMapper_FindThread(thread);
    if (!thread_info) {
        return LINUX_ESRCH;
    }

    if (policy) {
        *policy = 0;  // SCHED_OTHER equivalent
    }

    return 0;
}

int pthreadEmu_pthreadSetAffinity(uint32_t thread, size_t size, const uint8_t *cpuSet)
{
    if (!cpuSet || !size)
        return LINUX_EINVAL;

    DWORD_PTR mask = 0;
    for (size_t i = 0; i < size; ++i) {
        if (i < sizeof(mask))
            mask |= (DWORD_PTR)cpuSet[i] << (8 * i);
        else if (cpuSet[i])
            return LINUX_EINVAL;
    }
    if (!mask)
        return LINUX_EINVAL;

    PthreadThreadInternal *info = pthreadMapper_FindThread(thread);
    if (!info || !info->handle || info->exited)
        return LINUX_ESRCH;
    if (SetThreadAffinityMask(info->handle, mask))
        return 0;
    return GetLastError() == ERROR_ACCESS_DENIED ? LINUX_EPERM : LINUX_EINVAL;
}

int pthreadEmu_schedYield(void) {
    SwitchToThread();
    return 0;
}

// ============================================================
// Concurrency Functions
// (Not declared in pthreadEmu.h; kept as additional functions)
// ============================================================

static int s_concurrency_level = 0;

int pthreadEmu_pthreadGetConcurrency(void) {
    return s_concurrency_level;
}

int pthreadEmu_pthreadSetConcurrency(int new_level) {
    if (new_level < 0) {
        return LINUX_EINVAL;
    }
    s_concurrency_level = new_level;
    return 0;
}
