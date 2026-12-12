#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>

#include <errno.h>
#include <io.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "linuxEvents.h"
#include "network.h"
#include "../devices/device.h"
#include "symbol.h"

enum
{
    FIRST_EVENT_FD = 4096,
    MAX_EVENT_FDS = 256,
    MAX_WATCHES = 256,
    NONBLOCK = 0x800,
    CLOEXEC = 0x80000,
    SEMAPHORE = 1,
    TIMER_ABSOLUTE = 1,
    REALTIME_CLOCK = 0,
    MONOTONIC_CLOCK = 1,
    EVENT_IN = 0x001,
    EVENT_PRI = 0x002,
    EVENT_OUT = 0x004,
    EVENT_ERR = 0x008,
    EVENT_HUP = 0x010,
    EVENT_RDHUP = 0x2000,
    EVENT_ONESHOT = 1u << 30,
};

#define EVENT_EDGE UINT32_C(0x80000000)

typedef enum { UNUSED, COUNTER, TIMER, POLLER } EventType;

typedef struct
{
    int32_t seconds;
    int32_t nanoseconds;
} GuestTimespec32;

typedef struct
{
    GuestTimespec32 interval;
    GuestTimespec32 value;
} GuestTimerSpec;

typedef struct __attribute__((packed))
{
    uint32_t events;
    uint64_t data;
} GuestEpollEvent;

typedef struct
{
    int fd;
    GuestEpollEvent event;
    uint32_t reported;
    bool disabled;
} Watch;

typedef struct
{
    EventType type;
    int flags;
    unsigned generation;
    uint64_t counter;
    int clock;
    uint64_t deadline;
    uint64_t interval;
    Watch *watches;
    size_t watchCount;
    size_t nextWatch;
} EventDescriptor;

static EventDescriptor descriptors[MAX_EVENT_FDS];
static SRWLOCK eventLock = SRWLOCK_INIT;
static CONDITION_VARIABLE eventChanged = CONDITION_VARIABLE_INIT;
static unsigned nextGeneration;

static bool is_event_fd(int fd)
{
    return fd >= FIRST_EVENT_FD && fd < FIRST_EVENT_FD + MAX_EVENT_FDS;
}

static EventDescriptor *get_descriptor(int fd)
{
    if (!is_event_fd(fd) || descriptors[fd - FIRST_EVENT_FD].type == UNUSED)
        return NULL;
    return &descriptors[fd - FIRST_EVENT_FD];
}

static int event_error(int error)
{
    errno = error;
    return -1;
}

static int new_descriptor(EventDescriptor descriptor)
{
    AcquireSRWLockExclusive(&eventLock);
    for (int i = 0; i < MAX_EVENT_FDS; ++i)
    {
        if (descriptors[i].type == UNUSED)
        {
            descriptor.generation = ++nextGeneration;
            descriptors[i] = descriptor;
            ReleaseSRWLockExclusive(&eventLock);
            return FIRST_EVENT_FD + i;
        }
    }
    ReleaseSRWLockExclusive(&eventLock);
    free(descriptor.watches);
    return event_error(EMFILE);
}

static uint64_t clock_nanoseconds(int clock)
{
    if (clock == REALTIME_CLOCK)
    {
        FILETIME time;
        GetSystemTimeAsFileTime(&time);
        uint64_t ticks = ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
        return (ticks - 116444736000000000ULL) * 100;
    }
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return (counter.QuadPart / frequency.QuadPart) * 1000000000ULL +
        (counter.QuadPart % frequency.QuadPart) * 1000000000ULL / frequency.QuadPart;
}

static DWORD wait_milliseconds(uint64_t ns)
{
    uint64_t ms = ns / 1000000 + (ns % 1000000 != 0);
    return ms < INFINITE ? (DWORD)ms : INFINITE - 1;
}

static void refresh_timer(EventDescriptor *descriptor)
{
    if (!descriptor->deadline)
        return;
    uint64_t now = clock_nanoseconds(descriptor->clock);
    if (now < descriptor->deadline)
        return;
    uint64_t count = 1;
    if (descriptor->interval)
    {
        count += (now - descriptor->deadline) / descriptor->interval;
        descriptor->deadline += count * descriptor->interval;
    }
    else
        descriptor->deadline = 0;
    descriptor->counter += count;
}

static void reset_reported(int fd, uint32_t flags)
{
    for (size_t i = 0; i < MAX_EVENT_FDS; ++i)
    {
        EventDescriptor *poller = &descriptors[i];
        if (poller->type != POLLER)
            continue;
        for (size_t j = 0; j < poller->watchCount; ++j)
        {
            if (poller->watches[j].fd == fd)
                poller->watches[j].reported &= ~flags;
        }
    }
}

static void remove_watches(int fd)
{
    for (size_t i = 0; i < MAX_EVENT_FDS; ++i)
    {
        EventDescriptor *poller = &descriptors[i];
        if (poller->type != POLLER)
            continue;
        for (size_t j = 0; j < poller->watchCount; ++j)
        {
            if (poller->watches[j].fd == fd)
            {
                poller->watches[j] = poller->watches[--poller->watchCount];
                break;
            }
        }
    }
    WakeAllConditionVariable(&eventChanged);
}

bool linux_events_close(int fd, int *result)
{
    if (!is_event_fd(fd))
        return false;
    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *descriptor = get_descriptor(fd);
    if (descriptor)
    {
        free(descriptor->watches);
        *descriptor = (EventDescriptor){0};
        remove_watches(fd);
    }
    ReleaseSRWLockExclusive(&eventLock);
    *result = descriptor ? 0 : event_error(EBADF);
    return true;
}

void linux_events_socket_closed(int fd)
{
    AcquireSRWLockExclusive(&eventLock);
    remove_watches(fd);
    ReleaseSRWLockExclusive(&eventLock);
}

void linux_events_socket_drained(int fd)
{
    /* A read can drain the socket and a packet can refill it between polls. */
    AcquireSRWLockExclusive(&eventLock);
    reset_reported(fd, EVENT_IN);
    ReleaseSRWLockExclusive(&eventLock);
}

bool linux_events_read(int fd, void *buffer, size_t size, ssize_t *result)
{
    if (!is_event_fd(fd))
        return false;
    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *descriptor = get_descriptor(fd);
    int error = EBADF;
    if (descriptor && descriptor->type != POLLER)
    {
        unsigned generation = descriptor->generation;
        error = size >= sizeof(uint64_t) ? 0 : EINVAL;
        while (!error)
        {
            if (descriptor->type == TIMER)
                refresh_timer(descriptor);
            if (descriptor->counter)
            {
                uint64_t value = descriptor->flags & SEMAPHORE ? 1 : descriptor->counter;
                descriptor->counter -= value;
                memcpy(buffer, &value, sizeof(value));
                if (!descriptor->counter)
                    reset_reported(fd, EVENT_IN);
                WakeAllConditionVariable(&eventChanged);
                break;
            }
            if (descriptor->flags & NONBLOCK)
            {
                error = EAGAIN;
                break;
            }
            DWORD delay = INFINITE;
            if (descriptor->deadline)
            {
                uint64_t now = clock_nanoseconds(descriptor->clock);
                delay = now < descriptor->deadline ? wait_milliseconds(descriptor->deadline - now) : 0;
            }
            SleepConditionVariableSRW(&eventChanged, &eventLock, delay, 0);
            if (descriptor->generation != generation)
                error = EBADF;
        }
    }
    ReleaseSRWLockExclusive(&eventLock);
    *result = error ? event_error(error) : (ssize_t)sizeof(uint64_t);
    return true;
}

bool linux_events_write(int fd, const void *buffer, size_t size, ssize_t *result)
{
    if (!is_event_fd(fd))
        return false;
    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *descriptor = get_descriptor(fd);
    int error = descriptor ? EINVAL : EBADF;
    if (descriptor && descriptor->type == COUNTER && size >= sizeof(uint64_t))
    {
        uint64_t value;
        memcpy(&value, buffer, sizeof(value));
        unsigned generation = descriptor->generation;
        error = value == UINT64_MAX ? EINVAL : 0;
        while (!error && value > UINT64_MAX - 1 - descriptor->counter)
        {
            if (descriptor->flags & NONBLOCK)
                error = EAGAIN;
            else
            {
                SleepConditionVariableSRW(&eventChanged, &eventLock, INFINITE, 0);
                if (descriptor->generation != generation)
                    error = EBADF;
            }
        }
        if (!error)
        {
            descriptor->counter += value;
            if (descriptor->counter == UINT64_MAX - 1)
                reset_reported(fd, EVENT_OUT);
            WakeAllConditionVariable(&eventChanged);
        }
    }
    ReleaseSRWLockExclusive(&eventLock);
    *result = error ? event_error(error) : (ssize_t)sizeof(uint64_t);
    return true;
}

static int guest_eventfd(unsigned initial, int flags)
{
    if (flags & ~(NONBLOCK | CLOEXEC | SEMAPHORE))
        return event_error(EINVAL);
    return new_descriptor((EventDescriptor){.type = COUNTER, .flags = flags, .counter = initial});
}

static int guest_timerfd_create(int clock, int flags)
{
    if ((clock != REALTIME_CLOCK && clock != MONOTONIC_CLOCK) || (flags & ~(NONBLOCK | CLOEXEC)))
        return event_error(EINVAL);
    return new_descriptor((EventDescriptor){.type = TIMER, .flags = flags, .clock = clock});
}

static bool timespec_nanoseconds(GuestTimespec32 time, uint64_t *ns)
{
    if (time.seconds < 0 || time.nanoseconds < 0 || time.nanoseconds >= 1000000000)
        return false;
    *ns = (uint64_t)time.seconds * 1000000000 + time.nanoseconds;
    return true;
}

static GuestTimespec32 nanoseconds_timespec(uint64_t ns)
{
    return (GuestTimespec32){ ns / 1000000000, ns % 1000000000 };
}

static int guest_timerfd_settime(int fd, int flags, const GuestTimerSpec *spec, GuestTimerSpec *previous)
{
    uint64_t interval, value;
    if (!spec || (flags & ~TIMER_ABSOLUTE) || !timespec_nanoseconds(spec->interval, &interval) ||
        !timespec_nanoseconds(spec->value, &value))
        return event_error(EINVAL);

    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *descriptor = get_descriptor(fd);
    if (!descriptor || descriptor->type != TIMER)
    {
        ReleaseSRWLockExclusive(&eventLock);
        return event_error(descriptor ? EINVAL : EBADF);
    }
    refresh_timer(descriptor);
    uint64_t now = clock_nanoseconds(descriptor->clock);
    if (previous)
    {
        previous->interval = nanoseconds_timespec(descriptor->interval);
        previous->value = nanoseconds_timespec(descriptor->deadline > now ? descriptor->deadline - now : 0);
    }
    descriptor->interval = interval;
    descriptor->deadline = value && !(flags & TIMER_ABSOLUTE) ? now + value : value;
    descriptor->counter = 0;
    reset_reported(fd, EVENT_IN);
    WakeAllConditionVariable(&eventChanged);
    ReleaseSRWLockExclusive(&eventLock);
    return 0;
}

static int guest_epoll_create1(int flags)
{
    if (flags & ~CLOEXEC)
        return event_error(EINVAL);
    Watch *watches = calloc(MAX_WATCHES, sizeof(*watches));
    if (!watches)
        return event_error(ENOMEM);
    return new_descriptor((EventDescriptor){.type = POLLER, .flags = flags, .watches = watches});
}

static int guest_epoll_create(int size)
{
    return size > 0 ? guest_epoll_create1(0) : event_error(EINVAL);
}

static int guest_epoll_ctl(int epfd, int operation, int fd, const GuestEpollEvent *event)
{
    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *poller = get_descriptor(epfd);
    EventDescriptor *target = get_descriptor(fd);
    int result = 0;
    if (!poller || (!target && guest_socket_handle(fd) == INVALID_SOCKET))
        result = event_error(EBADF);
    else if (poller->type != POLLER || (target && target->type == POLLER))
        result = event_error(EINVAL);
    else
    {
        size_t index = 0;
        while (index < poller->watchCount && poller->watches[index].fd != fd)
            ++index;
        if (operation == 2 && index < poller->watchCount) /* EPOLL_CTL_DEL */
            poller->watches[index] = poller->watches[--poller->watchCount];
        else if (operation == 1 && index < poller->watchCount) /* EPOLL_CTL_ADD */
            result = event_error(EEXIST);
        else if ((operation == 2 || operation == 3) && index == poller->watchCount)
            result = event_error(ENOENT);
        else if (!event || (operation != 1 && operation != 3))
            result = event_error(EINVAL);
        else if (operation == 1 && poller->watchCount == MAX_WATCHES)
            result = event_error(ENOSPC);
        else
        {
            poller->watches[index] = (Watch){.fd = fd, .event = *event};
            if (operation == 1)
                ++poller->watchCount;
        }
        WakeAllConditionVariable(&eventChanged);
    }
    ReleaseSRWLockExclusive(&eventLock);
    return result;
}

static uint32_t watch_ready(Watch *watch, DWORD *delay)
{
    EventDescriptor *descriptor = get_descriptor(watch->fd);
    if (descriptor)
    {
        if (descriptor->type == TIMER)
        {
            refresh_timer(descriptor);
            if (descriptor->deadline && !descriptor->counter)
            {
                uint64_t now = clock_nanoseconds(descriptor->clock);
                DWORD next = now < descriptor->deadline ? wait_milliseconds(descriptor->deadline - now) : 0;
                if (next < *delay)
                    *delay = next;
            }
        }
        return (descriptor->counter ? EVENT_IN : 0) |
            (descriptor->type == COUNTER && descriptor->counter < UINT64_MAX - 1 ? EVENT_OUT : 0);
    }

    SOCKET socket = guest_socket_handle(watch->fd);
    if (socket == INVALID_SOCKET)
        return 0;
    WSAPOLLFD poll = { .fd = socket };
    uint32_t events = watch->event.events;
    if (events & (EVENT_IN | EVENT_RDHUP))
        poll.events |= POLLRDNORM;
    if (events & EVENT_OUT)
        poll.events |= POLLWRNORM;
    if (events & EVENT_PRI)
        poll.events |= POLLRDBAND; /* Winsock reports out-of-band data with this flag. */
    if (*delay > 10)
        *delay = 10;
    if (WSAPoll(&poll, 1, 0) <= 0)
        return 0;
    return (poll.revents & POLLRDNORM ? EVENT_IN : 0) |
        (poll.revents & POLLWRNORM ? EVENT_OUT : 0) |
        (poll.revents & POLLRDBAND ? EVENT_PRI : 0) |
        (poll.revents & (POLLERR | POLLNVAL) ? EVENT_ERR : 0) |
        (poll.revents & POLLHUP ? EVENT_HUP | EVENT_RDHUP : 0);
}

static int guest_epoll_wait(int fd, GuestEpollEvent *events, int count, int timeout)
{
    if (!events || count <= 0)
        return event_error(EINVAL);
    uint64_t end = GetTickCount64() + (timeout > 0 ? timeout : 0);
    AcquireSRWLockExclusive(&eventLock);
    EventDescriptor *poller = get_descriptor(fd);
    if (!poller || poller->type != POLLER)
    {
        ReleaseSRWLockExclusive(&eventLock);
        return event_error(poller ? EINVAL : EBADF);
    }

    unsigned generation = poller->generation;
    int delivered = 0;
    for (;;)
    {
        uint64_t now = GetTickCount64();
        DWORD delay = timeout < 0 ? INFINITE : end > now ? (DWORD)(end - now) : 0;
        size_t start = poller->nextWatch;
        for (size_t i = 0; i < poller->watchCount && delivered < count; ++i)
        {
            size_t index = (start + i) % poller->watchCount;
            Watch *watch = &poller->watches[index];
            if (watch->disabled)
                continue;

            uint32_t ready = watch_ready(watch, &delay) & (watch->event.events | EVENT_ERR | EVENT_HUP);
            uint32_t fresh = watch->event.events & EVENT_EDGE ? ready & ~watch->reported : ready;
            watch->reported = ready;
            if (!fresh)
                continue;
            events[delivered++] = (GuestEpollEvent){.events = fresh, .data = watch->event.data};
            watch->disabled = (watch->event.events & EVENT_ONESHOT) != 0;
            poller->nextWatch = index + 1;
        }
        if (delivered || (timeout >= 0 && end <= GetTickCount64()))
            break;

        SleepConditionVariableSRW(&eventChanged, &eventLock, delay, 0);
        if (poller->generation != generation)
        {
            delivered = event_error(EBADF);
            break;
        }
    }
    ReleaseSRWLockExclusive(&eventLock);
    return delivered;
}

/*
 * poll(). Readiness comes from the same place as epoll's. Linux can also poll
 * message queues and epoll descriptors; here a message queue reports POLLNVAL
 * and an epoll descriptor never becomes ready.
 */
typedef struct
{
    int fd;
    int16_t events;
    int16_t revents;
} GuestPollFd;

enum
{
    POLL_IN = 0x001,
    POLL_PRI = 0x002,
    POLL_OUT = 0x004,
    POLL_ERR = 0x008,
    POLL_HUP = 0x010,
    POLL_NVAL = 0x020,
    POLL_RDNORM = 0x040,
    POLL_RDBAND = 0x080,
    POLL_WRNORM = 0x100,
    POLL_WRBAND = 0x200,
    POLL_RDHUP = 0x2000,
    /* Devices, pipes and consoles are checked again after this long. */
    RECHECK_MILLISECONDS = 10,
};

static void recheck_within(DWORD *delay)
{
    if (*delay > RECHECK_MILLISECONDS)
        *delay = RECHECK_MILLISECONDS;
}

/* Readiness of a descriptor that is not a socket or an event descriptor:
   a host file, pipe or console behind a CRT descriptor. */
static uint32_t host_file_ready(int fd, DWORD *delay)
{
    HANDLE handle = (HANDLE)_get_osfhandle(fd);
    if (handle == INVALID_HANDLE_VALUE)
        return POLL_NVAL;

    DWORD mode;
    DWORD available = 0;
    switch (GetFileType(handle))
    {
    case FILE_TYPE_PIPE:
        recheck_within(delay);
        if (PeekNamedPipe(handle, NULL, 0, NULL, &available, NULL))
            return available ? EVENT_IN : 0;
        if (GetLastError() == ERROR_ACCESS_DENIED) /* the write end */
            return EVENT_OUT;
        return EVENT_HUP;
    case FILE_TYPE_CHAR:
        if (!GetConsoleMode(handle, &mode))
            return EVENT_IN | EVENT_OUT; /* a device such as NUL */
        recheck_within(delay);
        return EVENT_OUT | (WaitForSingleObject(handle, 0) == WAIT_OBJECT_0 ? EVENT_IN : 0);
    default:
        return EVENT_IN | EVENT_OUT; /* Linux always reports regular files ready. */
    }
}

static uint32_t descriptor_ready(int fd, uint32_t events, DWORD *delay)
{
    if (get_descriptor(fd) || guest_socket_handle(fd) != INVALID_SOCKET)
    {
        Watch watch = {.fd = fd, .event = {.events = events}};
        return watch_ready(&watch, delay);
    }
    DeviceDescriptor *device = getDevice(fd);
    if (device)
    {
        /* Device writes complete at once; reads wait for readReady when the
           device has it. */
        if (!device->readReady)
            return EVENT_IN | EVENT_OUT;
        recheck_within(delay);
        return EVENT_OUT | (device->readReady(fd) ? EVENT_IN : 0);
    }
    return host_file_ready(fd, delay);
}

static int16_t poll_result(int16_t requested, uint32_t ready)
{
    uint32_t result = ready & (EVENT_ERR | EVENT_HUP | EVENT_RDHUP | POLL_NVAL);
    if (ready & EVENT_IN)
        result |= POLL_IN | POLL_RDNORM;
    if (ready & EVENT_PRI)
        result |= POLL_PRI | POLL_RDBAND;
    if (ready & EVENT_OUT)
        result |= POLL_OUT | POLL_WRNORM | POLL_WRBAND;
    return (int16_t)(result & ((uint16_t)requested | POLL_ERR | POLL_HUP | POLL_NVAL));
}

static int guest_poll(GuestPollFd *fds, unsigned long count, int timeout)
{
    if (count && !fds)
        return event_error(EFAULT);

    uint64_t end = GetTickCount64() + (timeout > 0 ? timeout : 0);
    int readyCount = 0;
    AcquireSRWLockExclusive(&eventLock);
    for (;;)
    {
        uint64_t now = GetTickCount64();
        DWORD delay = timeout < 0 ? INFINITE : end > now ? (DWORD)(end - now) : 0;
        for (unsigned long i = 0; i < count; ++i)
        {
            fds[i].revents = 0;
            if (fds[i].fd < 0)
                continue;
            uint16_t requested = (uint16_t)fds[i].events;
            uint32_t events = (requested & (POLL_IN | POLL_PRI | POLL_OUT | POLL_RDHUP)) |
                (requested & POLL_RDNORM ? EVENT_IN : 0) |
                (requested & POLL_RDBAND ? EVENT_PRI : 0) |
                (requested & (POLL_WRNORM | POLL_WRBAND) ? EVENT_OUT : 0);
            fds[i].revents = poll_result(fds[i].events, descriptor_ready(fds[i].fd, events, &delay));
            if (fds[i].revents)
                ++readyCount;
        }
        if (readyCount || (timeout >= 0 && end <= GetTickCount64()))
            break;
        SleepConditionVariableSRW(&eventChanged, &eventLock, delay, 0);
    }
    ReleaseSRWLockExclusive(&eventLock);
    return readyCount;
}

void linux_events_init(void)
{
    symbol_register("poll", guest_poll, NULL);
    symbol_register("eventfd", guest_eventfd, NULL);
    symbol_register("timerfd_create", guest_timerfd_create, NULL);
    symbol_register("timerfd_settime", guest_timerfd_settime, NULL);
    symbol_register("epoll_create", guest_epoll_create, NULL);
    symbol_register("epoll_create1", guest_epoll_create1, NULL);
    symbol_register("epoll_ctl", guest_epoll_ctl, NULL);
    symbol_register("epoll_wait", guest_epoll_wait, NULL);
}
