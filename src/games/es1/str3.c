#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <string.h>

#include "str3.h"
#include "devices/device.h"
#include "log/log.h"

enum {
    COMMAND_SIZE = 10,
    STATUS_SIZE = 3,
    STATUS_INTERVAL_MS = 4,
    WHEEL_CENTER = 0x1ff,
    LINUX_FIONREAD = 0x541b,
};

static SRWLOCK lock = SRWLOCK_INIT;
static bool powered, commandReceived, loggedCommand;
static uint8_t command[COMMAND_SIZE];
static size_t commandSize;
static uint8_t reply[3 * STATUS_SIZE];
static size_t replyOffset, replySize;
static ULONGLONG nextStatus;
static Str3ForceSink forceSink;

void str3_set_force_sink(Str3ForceSink sink)
{
    AcquireSRWLockExclusive(&lock);
    forceSink = sink;
    ReleaseSRWLockExclusive(&lock);
}

void str3_set_motor_power(bool running)
{
    AcquireSRWLockExclusive(&lock);
    if (powered != running) {
        powered = running;
        nextStatus = 0;
        if (!running && forceSink)
            forceSink(NULL);
        log_debug(plfFFB, "STR3: motor %s", running ? "powered on (C01)" : "powered off (C06)");
    }
    ReleaseSRWLockExclusive(&lock);
}

static void prepare_reply(void)
{
    ULONGLONG now = GetTickCount64();
    if (replyOffset < replySize || now < nextStatus)
        return;

    memcpy(reply, powered ? "C01" : "C06", STATUS_SIZE);
    reply[3] = 'H';
    reply[4] = WHEEL_CENTER >> 8;
    reply[5] = WHEEL_CENTER & 0xff;
    replyOffset = 0;
    replySize = 2 * STATUS_SIZE;
    if (commandReceived) {
        memcpy(reply + replySize, "E00", STATUS_SIZE);
        replySize += STATUS_SIZE;
        commandReceived = false;
    }
    nextStatus = now + STATUS_INTERVAL_MS;
}

static ssize_t read_port(int fd, void *buffer, size_t count)
{
    (void)fd;
    if (!count)
        return 0;

    AcquireSRWLockExclusive(&lock);
    prepare_reply();
    size_t available = replySize - replyOffset;
    if (count > available)
        count = available;
    memcpy(buffer, reply + replyOffset, count);
    replyOffset += count;
    ReleaseSRWLockExclusive(&lock);
    errno = count ? 0 : EAGAIN;
    return count ? (ssize_t)count : -1;
}

static ssize_t write_port(int fd, const void *buffer, size_t count)
{
    (void)fd;
    const uint8_t *bytes = buffer;
    AcquireSRWLockExclusive(&lock);
    for (size_t i = 0; i < count; i++) {
        if (commandSize < 2 && bytes[i] != 0xff) {
            commandSize = 0;
            continue;
        }
        command[commandSize++] = bytes[i];
        if (commandSize == sizeof(command)) {
            commandSize = 0;
            commandReceived = true;
            if (!loggedCommand) {
                loggedCommand = true;
                log_info(plfFFB, "STR3: first command %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                         command[0], command[1], command[2], command[3], command[4],
                         command[5], command[6], command[7], command[8], command[9]);
            }
            if (powered && forceSink) {
                Str3Forces forces = {
                    .torque = (command[2] | (command[3] << 8)) & STR3_TORQUE_MASK,
                    .spring = command[4] & STR3_COEFFICIENT_MAX,
                    .viscosity = command[6] & STR3_COEFFICIENT_MAX,
                    .reflect = (int8_t)command[8],
                };
                forceSink(&forces);
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    errno = 0;
    return (ssize_t)count;
}

static int ioctl_port(int fd, unsigned long request, void *data)
{
    (void)fd;
    if (request == LINUX_FIONREAD && data) {
        AcquireSRWLockExclusive(&lock);
        prepare_reply();
        *(int *)data = (int)(replySize - replyOffset);
        ReleaseSRWLockExclusive(&lock);
    }
    return 0;
}

static int close_port(int fd)
{
    (void)fd;
    AcquireSRWLockExclusive(&lock);
    commandSize = 0;
    commandReceived = false;
    replyOffset = replySize = 0;
    nextStatus = 0;
    if (forceSink)
        forceSink(NULL);
    ReleaseSRWLockExclusive(&lock);
    return 0;
}

void str3_attach(void)
{
    DeviceDescriptor board = {
        .fd = -1,
        .mountPoint = "/dev/ttyS0",
        .redirectPoint = "NUL",
        .emulate = 1,
        .type = DEVICE_TYPE_SERIAL0,
        .name = "STR3",
        .ioctl = ioctl_port,
        .read = read_port,
        .write = write_port,
        .close = close_port,
    };
    if (attachDevice(&board) == 0)
        log_info(plfFFB, "STR3: board attached on %s", board.mountPoint);
    else
        log_error(plfFFB, "STR3: cannot attach board on %s", board.mountPoint);
}
