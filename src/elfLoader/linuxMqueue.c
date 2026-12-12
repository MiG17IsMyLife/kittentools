// POSIX message queues for the guest.
//
// A queue is shared by every process of one game run: the process kitten started and the
// processes it replays for guest fork() calls (see guestProcess.c). Each queue lives in a named
// shared-memory block guarded by a named mutex, with two named semaphores that count the
// messages in the queue and the free slots. A family-wide name table maps queue names to queue
// instances, so mq_unlink removes the name while open descriptors keep using their instance.
//
// Differences from Linux, stated rather than hidden:
// - Queues are shared only within one game run, not with unrelated processes.
// - A queue exists while some process of the run has it open. Linux keeps a named queue and its
//   messages until mq_unlink even when nobody has it open; here it is destroyed with the last
//   descriptor, and its name then reads as absent.
// - mq_notify supports SIGEV_NONE and SIGEV_THREAD only. mq_timedsend, mq_timedreceive and
//   mq_setattr are not provided.
// - A process that dies while blocked in mq_receive stays counted as a waiting receiver, so the
//   queue's notification no longer fires.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "guestProcess.h"
#include "ipc.h"
#include "pthread/pthreadEmu.h"
#include "symbol.h"

enum
{
    QUEUE_FD_BASE = 8192,
    MAX_QUEUE_FDS = 128,
    MAX_NAMED_QUEUES = 256,
    QUEUE_NAME_MAX = 255,
    DEFAULT_CAPACITY = 10,
    DEFAULT_MESSAGE_SIZE = 8192,
    MAX_CAPACITY = 1024,
    MAX_MESSAGE_SIZE = 1048576,
    MAX_PRIORITY = 32768,
    OPEN_ACCESS_MASK = 3,
    OPEN_WRITE_ONLY = 1,
    OPEN_CREATE = 0x40,
    OPEN_EXCL = 0x80,
    OPEN_NONBLOCK = 0x800,
    NOTIFY_NONE = 1,
    NOTIFY_THREAD = 2,
    LINUX_EMSGSIZE = 90,
    LINUX_ENOSPC = 28,
    LINUX_ENAMETOOLONG = 36,
};

typedef struct
{
    int32_t flags, capacity, messageSize, count;
    int32_t reserved[4];
} GuestMqAttr;

typedef struct
{
    uint32_t value;
    int32_t signal, mode;
    void (*callback)(uint32_t);
    const void *attributes;
} GuestMqNotify;

// Shared between the processes of one game run.

typedef struct
{
    char name[QUEUE_NAME_MAX + 1];
    uint32_t instance; // 0 marks a free entry.
} NameEntry;

typedef struct
{
    uint32_t nextInstance;
    NameEntry entries[MAX_NAMED_QUEUES];
} NameTable;

typedef struct
{
    int32_t capacity, messageSize, count, receivers;
    uint32_t nextSequence;
    uint32_t notifyPid, notifyToken; // notifyPid 0: no registration.
} SharedQueue;

typedef struct
{
    int32_t used;
    uint32_t priority, size, sequence;
    char data[];
} Slot;

// Local to this process.

typedef struct Instance
{
    struct Instance *next;
    uint32_t id;
    unsigned references;
    SharedQueue *shared;
    HANDLE mapping, lock, items, spaces;
    HANDLE notifyEvent, notifyWait; // Set while this process holds the queue's registration.
    GuestMqNotify notification;
} Instance;

typedef struct
{
    Instance *instance;
    int flags;
} QueueHandle;

static QueueHandle handles[MAX_QUEUE_FDS];
static Instance *instances;
static SRWLOCK localLock = SRWLOCK_INIT;
static INIT_ONCE namesOnce = INIT_ONCE_STATIC_INIT;
static HANDLE namesMapping, namesLock;
static NameTable *names;
static uint32_t nextNotifyToken;

static int mq_error(int error)
{
    errno = error;
    return -1;
}

// The game run is identified by the process kitten started: a replayed child names its parent.
static DWORD family_id(void)
{
    return guest_process_is_replay() ? (DWORD)guest_process_parent_pid() : GetCurrentProcessId();
}

static void object_name(char *buffer, size_t size, const char *kind, uint32_t instance)
{
    snprintf(buffer, size, "Local\\KittenMq.%lu.%lu.%s", (unsigned long)family_id(),
             (unsigned long)instance, kind);
}

// A mutex left by a process that died is acquired as abandoned; the shared state it guards is
// updated in single steps, so it is still consistent and is used as is.
static void lock_shared(HANDLE mutex)
{
    WaitForSingleObject(mutex, INFINITE);
}

static BOOL CALLBACK open_name_table(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;
    char name[96];
    object_name(name, sizeof(name), "NamesLock", 0);
    namesLock = CreateMutexA(NULL, FALSE, name);
    object_name(name, sizeof(name), "Names", 0);
    namesMapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(NameTable), name);
    if (namesMapping)
        names = MapViewOfFile(namesMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NameTable));
    return namesLock && names;
}

static size_t slot_stride(int32_t messageSize)
{
    return (sizeof(Slot) + (size_t)messageSize + 3) & ~(size_t)3;
}

static Slot *queue_slot(SharedQueue *queue, int32_t index)
{
    return (Slot *)((char *)(queue + 1) + slot_stride(queue->messageSize) * (size_t)index);
}

static void close_instance_objects(Instance *instance)
{
    if (instance->shared)
        UnmapViewOfFile(instance->shared);
    if (instance->mapping)
        CloseHandle(instance->mapping);
    if (instance->lock)
        CloseHandle(instance->lock);
    if (instance->items)
        CloseHandle(instance->items);
    if (instance->spaces)
        CloseHandle(instance->spaces);
    free(instance);
}

// Opens the shared objects of a queue instance; with create, makes them first.
static Instance *attach_instance(uint32_t id, int32_t capacity, int32_t messageSize, int create)
{
    Instance *instance = calloc(1, sizeof(*instance));
    if (!instance)
        return NULL;
    instance->id = id;

    char name[96];
    object_name(name, sizeof(name), "Lock", id);
    instance->lock = create ? CreateMutexA(NULL, FALSE, name) : OpenMutexA(SYNCHRONIZE, FALSE, name);
    object_name(name, sizeof(name), "Data", id);
    if (create)
    {
        uint64_t size = sizeof(SharedQueue) + slot_stride(messageSize) * (uint64_t)capacity;
        instance->mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                               (DWORD)(size >> 32), (DWORD)size, name);
    }
    else
        instance->mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (instance->mapping)
        instance->shared = MapViewOfFile(instance->mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!instance->lock || !instance->shared)
    {
        close_instance_objects(instance);
        return NULL;
    }
    if (create)
    {
        instance->shared->capacity = capacity;
        instance->shared->messageSize = messageSize;
    }

    const DWORD access = SYNCHRONIZE | SEMAPHORE_MODIFY_STATE;
    object_name(name, sizeof(name), "Items", id);
    instance->items = create ? CreateSemaphoreA(NULL, 0, capacity, name) : OpenSemaphoreA(access, FALSE, name);
    object_name(name, sizeof(name), "Spaces", id);
    instance->spaces =
        create ? CreateSemaphoreA(NULL, capacity, capacity, name) : OpenSemaphoreA(access, FALSE, name);
    if (!instance->items || !instance->spaces)
    {
        close_instance_objects(instance);
        return NULL;
    }
    return instance;
}

static NameEntry *find_name(const char *name)
{
    for (int i = 0; i < MAX_NAMED_QUEUES; ++i)
        if (names->entries[i].instance && strcmp(names->entries[i].name, name) == 0)
            return &names->entries[i];
    return NULL;
}

static Instance *find_local_instance(uint32_t id)
{
    for (Instance *instance = instances; instance; instance = instance->next)
        if (instance->id == id)
            return instance;
    return NULL;
}

// The caller holds localLock. Ends this process's notification registration on the queue.
static void cancel_registration(Instance *instance)
{
    if (!instance->notifyEvent)
        return;
    lock_shared(instance->lock);
    if (instance->shared->notifyPid == GetCurrentProcessId())
        instance->shared->notifyPid = 0;
    ReleaseMutex(instance->lock);
    // Waits for a callback already running; that callback only starts a guest thread.
    UnregisterWaitEx(instance->notifyWait, INVALID_HANDLE_VALUE);
    CloseHandle(instance->notifyEvent);
    instance->notifyEvent = NULL;
    instance->notifyWait = NULL;
}

// The caller holds localLock.
static void release_instance(Instance *instance)
{
    if (--instance->references)
        return;
    cancel_registration(instance);
    Instance **entry = &instances;
    while (*entry != instance)
        entry = &(*entry)->next;
    *entry = instance->next;
    close_instance_objects(instance);
}

static Instance *acquire_handle(int fd, int *flags)
{
    Instance *instance = NULL;
    AcquireSRWLockExclusive(&localLock);
    if (fd >= QUEUE_FD_BASE && fd < QUEUE_FD_BASE + MAX_QUEUE_FDS && handles[fd - QUEUE_FD_BASE].instance)
    {
        instance = handles[fd - QUEUE_FD_BASE].instance;
        *flags = handles[fd - QUEUE_FD_BASE].flags;
        ++instance->references;
    }
    ReleaseSRWLockExclusive(&localLock);
    return instance;
}

static void release_handle(Instance *instance)
{
    AcquireSRWLockExclusive(&localLock);
    release_instance(instance);
    ReleaseSRWLockExclusive(&localLock);
}

// The caller holds the name table lock. Returns the queue that the name refers to, or NULL. A
// name whose queue was destroyed with its last descriptor is removed here.
static Instance *open_named(NameEntry *entry)
{
    Instance *instance = find_local_instance(entry->instance);
    if (instance)
    {
        ++instance->references;
        return instance;
    }
    instance = attach_instance(entry->instance, 0, 0, 0);
    if (!instance)
    {
        entry->instance = 0;
        return NULL;
    }
    instance->references = 1;
    instance->next = instances;
    instances = instance;
    return instance;
}

static int create_named(const char *name, const GuestMqAttr *attributes, Instance **created)
{
    int32_t capacity = attributes ? attributes->capacity : DEFAULT_CAPACITY;
    int32_t messageSize = attributes ? attributes->messageSize : DEFAULT_MESSAGE_SIZE;
    if (capacity <= 0 || capacity > MAX_CAPACITY || messageSize <= 0 || messageSize > MAX_MESSAGE_SIZE)
        return EINVAL;

    NameEntry *entry = NULL;
    for (int i = 0; i < MAX_NAMED_QUEUES && !entry; ++i)
        if (!names->entries[i].instance)
            entry = &names->entries[i];
    if (!entry)
        return LINUX_ENOSPC;

    uint32_t id = ++names->nextInstance;
    Instance *instance = attach_instance(id, capacity, messageSize, 1);
    if (!instance)
        return ENOMEM;
    strcpy(entry->name, name);
    entry->instance = id;
    instance->references = 1;
    instance->next = instances;
    instances = instance;
    *created = instance;
    return 0;
}

static int guest_mq_open(const char *name, int flags, ...)
{
    if (!name || name[0] != '/' || !name[1] || strchr(name + 1, '/') ||
        (flags & OPEN_ACCESS_MASK) == OPEN_ACCESS_MASK)
        return mq_error(EINVAL);
    if (strlen(name + 1) > QUEUE_NAME_MAX)
        return mq_error(LINUX_ENAMETOOLONG);
    if (!InitOnceExecuteOnce(&namesOnce, open_name_table, NULL, NULL))
        return mq_error(ENOMEM);

    const GuestMqAttr *attributes = NULL;
    if (flags & OPEN_CREATE)
    {
        va_list arguments;
        va_start(arguments, flags);
        (void)va_arg(arguments, unsigned);
        attributes = va_arg(arguments, const GuestMqAttr *);
        va_end(arguments);
    }

    AcquireSRWLockExclusive(&localLock);
    int slot = 0;
    while (slot < MAX_QUEUE_FDS && handles[slot].instance)
        ++slot;
    int error = slot == MAX_QUEUE_FDS ? EMFILE : 0;
    Instance *instance = NULL;
    if (!error)
    {
        lock_shared(namesLock);
        NameEntry *entry = find_name(name + 1);
        if (entry)
            instance = open_named(entry);
        if (instance && (flags & (OPEN_CREATE | OPEN_EXCL)) == (OPEN_CREATE | OPEN_EXCL))
        {
            release_instance(instance);
            instance = NULL;
            error = EEXIST;
        }
        else if (!instance)
            error = (flags & OPEN_CREATE) ? create_named(name + 1, attributes, &instance) : ENOENT;
        ReleaseMutex(namesLock);
    }
    if (!error)
    {
        handles[slot].instance = instance;
        handles[slot].flags = flags;
    }
    ReleaseSRWLockExclusive(&localLock);
    return error ? mq_error(error) : QUEUE_FD_BASE + slot;
}

static int guest_mq_close(int fd)
{
    AcquireSRWLockExclusive(&localLock);
    Instance *instance = NULL;
    if (fd >= QUEUE_FD_BASE && fd < QUEUE_FD_BASE + MAX_QUEUE_FDS)
    {
        instance = handles[fd - QUEUE_FD_BASE].instance;
        handles[fd - QUEUE_FD_BASE].instance = NULL;
    }
    if (instance)
    {
        // Linux removes a process's notification when it closes any descriptor of the queue.
        cancel_registration(instance);
        release_instance(instance);
    }
    ReleaseSRWLockExclusive(&localLock);
    return instance ? 0 : mq_error(EBADF);
}

static int guest_mq_unlink(const char *name)
{
    // glibc requires the leading slash and passes the rest of the name to the kernel.
    if (!name || name[0] != '/')
        return mq_error(EINVAL);
    ++name;
    if (strlen(name) > QUEUE_NAME_MAX)
        return mq_error(LINUX_ENAMETOOLONG);
    if (!InitOnceExecuteOnce(&namesOnce, open_name_table, NULL, NULL))
        return mq_error(ENOMEM);

    AcquireSRWLockExclusive(&localLock);
    lock_shared(namesLock);
    NameEntry *entry = find_name(name);
    Instance *instance = entry ? open_named(entry) : NULL;
    if (instance)
    {
        entry->instance = 0;
        release_instance(instance);
    }
    ReleaseMutex(namesLock);
    ReleaseSRWLockExclusive(&localLock);
    return instance ? 0 : mq_error(ENOENT);
}

static int guest_mq_getattr(int fd, GuestMqAttr *attributes)
{
    if (!attributes)
        return mq_error(EINVAL);
    int flags;
    Instance *instance = acquire_handle(fd, &flags);
    if (!instance)
        return mq_error(EBADF);
    lock_shared(instance->lock);
    memset(attributes, 0, sizeof(*attributes));
    attributes->flags = flags & OPEN_NONBLOCK;
    attributes->capacity = instance->shared->capacity;
    attributes->messageSize = instance->shared->messageSize;
    attributes->count = instance->shared->count;
    ReleaseMutex(instance->lock);
    release_handle(instance);
    return 0;
}

// Runs on the thread pool when another process (or this one) fires the registration. Like glibc,
// SIGEV_THREAD starts the callback on a new detached thread.
static VOID CALLBACK notification_fired(PVOID context, BOOLEAN timedOut)
{
    (void)timedOut;
    const GuestMqNotify *notification = context;
    void *attributes;
    uint32_t thread;
    pthreadEmu_pthreadAttrInit(&attributes);
    pthreadEmu_pthreadAttrSetdetachstate(&attributes, LINUX_PTHREAD_CREATE_DETACHED);
    // The callback takes the 4-byte sigval by value, which is passed exactly like the thread
    // routine's pointer argument; its missing return value is never read for a detached thread.
    pthreadEmu_pthreadCreate(&thread, &attributes, (void *(*)(void *))(void (*)(void))notification->callback,
                             (void *)(uintptr_t)notification->value);
    pthreadEmu_pthreadAttrDestroy(&attributes);
}

static void notify_event_name(char *buffer, size_t size, uint32_t instance, uint32_t pid, uint32_t token)
{
    char kind[48];
    snprintf(kind, sizeof(kind), "Notify.%lu.%lu", (unsigned long)pid, (unsigned long)token);
    object_name(buffer, size, kind, instance);
}

static int guest_mq_notify(int fd, const GuestMqNotify *notification)
{
    if (notification && notification->mode != NOTIFY_NONE &&
        (notification->mode != NOTIFY_THREAD || !notification->callback || notification->attributes))
        return mq_error(EINVAL);

    AcquireSRWLockExclusive(&localLock);
    Instance *instance = NULL;
    if (fd >= QUEUE_FD_BASE && fd < QUEUE_FD_BASE + MAX_QUEUE_FDS)
        instance = handles[fd - QUEUE_FD_BASE].instance;
    int error = instance ? 0 : EBADF;
    if (instance && !notification)
        cancel_registration(instance);
    else if (instance)
    {
        // A registration that already fired has been cleared in the queue; drop its leftovers.
        lock_shared(instance->lock);
        int ownedHere = instance->shared->notifyPid == GetCurrentProcessId();
        int busy = instance->shared->notifyPid != 0;
        ReleaseMutex(instance->lock);
        if (busy)
            error = EBUSY;
        else if (!ownedHere)
            cancel_registration(instance);
    }
    if (instance && notification && !error)
    {
        uint32_t token = ++nextNotifyToken;
        char name[96];
        notify_event_name(name, sizeof(name), instance->id, GetCurrentProcessId(), token);
        instance->notification = *notification;
        instance->notifyEvent = CreateEventA(NULL, FALSE, FALSE, name);
        if (!instance->notifyEvent ||
            !RegisterWaitForSingleObject(&instance->notifyWait, instance->notifyEvent, notification_fired,
                                         &instance->notification, INFINITE, WT_EXECUTEONLYONCE))
        {
            if (instance->notifyEvent)
                CloseHandle(instance->notifyEvent);
            instance->notifyEvent = NULL;
            error = ENOMEM;
        }
        else
        {
            lock_shared(instance->lock);
            instance->shared->notifyPid = GetCurrentProcessId();
            instance->shared->notifyToken = token;
            ReleaseMutex(instance->lock);
        }
    }
    ReleaseSRWLockExclusive(&localLock);
    return error ? mq_error(error) : 0;
}

// The caller holds the queue lock. Linux notifies when a message arrives in an empty queue that
// no receiver is waiting on; the registration is then removed.
static void fire_notification(Instance *instance)
{
    SharedQueue *queue = instance->shared;
    if (!queue->notifyPid || queue->count != 1 || queue->receivers)
        return;
    char name[96];
    notify_event_name(name, sizeof(name), instance->id, queue->notifyPid, queue->notifyToken);
    queue->notifyPid = 0;
    HANDLE event = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    if (event)
    {
        SetEvent(event);
        CloseHandle(event);
    }
}

static int guest_mq_send(int fd, const char *data, size_t size, unsigned priority)
{
    if (priority >= MAX_PRIORITY || (!data && size))
        return mq_error(EINVAL);
    int flags;
    Instance *instance = acquire_handle(fd, &flags);
    if (!instance)
        return mq_error(EBADF);
    int error = (flags & OPEN_ACCESS_MASK) == 0 ? EBADF : 0;
    SharedQueue *queue = instance->shared;
    if (!error && size > (size_t)queue->messageSize)
        error = LINUX_EMSGSIZE;
    if (!error && WaitForSingleObject(instance->spaces, (flags & OPEN_NONBLOCK) ? 0 : INFINITE) != WAIT_OBJECT_0)
        error = EAGAIN;
    if (!error)
    {
        lock_shared(instance->lock);
        int32_t index = 0;
        while (queue_slot(queue, index)->used)
            ++index;
        Slot *slot = queue_slot(queue, index);
        slot->used = 1;
        slot->priority = priority;
        slot->size = (uint32_t)size;
        slot->sequence = queue->nextSequence++;
        if (size)
            memcpy(slot->data, data, size);
        ++queue->count;
        fire_notification(instance);
        ReleaseMutex(instance->lock);
        ReleaseSemaphore(instance->items, 1, NULL);
    }
    release_handle(instance);
    return error ? mq_error(error) : 0;
}

// The caller holds the queue lock and a message is present. Highest priority first, oldest first
// within a priority.
static Slot *next_message(SharedQueue *queue)
{
    Slot *best = NULL;
    for (int32_t index = 0; index < queue->capacity; ++index)
    {
        Slot *slot = queue_slot(queue, index);
        if (slot->used && (!best || slot->priority > best->priority ||
                           (slot->priority == best->priority && (int32_t)(slot->sequence - best->sequence) < 0)))
            best = slot;
    }
    return best;
}

static ssize_t guest_mq_receive(int fd, char *data, size_t capacity, unsigned *priority)
{
    int flags;
    Instance *instance = acquire_handle(fd, &flags);
    if (!instance)
        return mq_error(EBADF);
    SharedQueue *queue = instance->shared;
    int error = (flags & OPEN_ACCESS_MASK) == OPEN_WRITE_ONLY ? EBADF
                : !data                                       ? EINVAL
                : capacity < (size_t)queue->messageSize       ? LINUX_EMSGSIZE
                                                              : 0;
    if (!error && (flags & OPEN_NONBLOCK))
    {
        if (WaitForSingleObject(instance->items, 0) != WAIT_OBJECT_0)
            error = EAGAIN;
    }
    else if (!error)
    {
        lock_shared(instance->lock);
        ++queue->receivers;
        ReleaseMutex(instance->lock);
        WaitForSingleObject(instance->items, INFINITE);
        lock_shared(instance->lock);
        --queue->receivers;
        ReleaseMutex(instance->lock);
    }

    ssize_t received = 0;
    if (!error)
    {
        lock_shared(instance->lock);
        Slot *slot = next_message(queue);
        received = slot->size;
        if (priority)
            *priority = slot->priority;
        memcpy(data, slot->data, slot->size);
        slot->used = 0;
        --queue->count;
        ReleaseMutex(instance->lock);
        ReleaseSemaphore(instance->spaces, 1, NULL);
    }
    release_handle(instance);
    return error ? mq_error(error) : received;
}

void linux_mqueue_init(void)
{
    symbol_register("mq_open", guest_mq_open, NULL);
    symbol_register("mq_close", guest_mq_close, NULL);
    symbol_register("mq_unlink", guest_mq_unlink, NULL);
    symbol_register("mq_getattr", guest_mq_getattr, NULL);
    symbol_register("mq_send", guest_mq_send, NULL);
    symbol_register("mq_receive", guest_mq_receive, NULL);
    symbol_register("mq_notify", guest_mq_notify, NULL);
}
