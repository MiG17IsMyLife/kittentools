#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "es1Runtime.h"
#include "devices/device.h"
#include "elfLoader/elfLoader.h"
#include "elfLoader/guestProcess.h"
#include "elfLoader/libc.h"
#include "hooks/file.h"
#include "graphics/gui.h"
#include "log/log.h"

static SystemCommandHandler monitorCommand;

/* Supply the guest TLS library with fresh OS randomness on every read. */
static ssize_t read_random(int fd, void *buffer, size_t count)
{
    size_t done = 0;
    while (done < count)
    {
        unsigned int value;
        if (rand_s(&value) != 0)
        {
            errno = EIO;
            return done ? (ssize_t)done : -1;
        }
        size_t n = count - done < sizeof(value) ? count - done : sizeof(value);
        memcpy((unsigned char *)buffer + done, &value, n);
        done += n;
    }
    return (ssize_t)done;
}

void es1_prepare_runtime(void)
{
    DeviceDescriptor randomDevice = {
        .fd = -1,
        .emulate = 1,
        .mountPoint = "/dev/urandom",
        .redirectPoint = "NUL",
        .name = "Windows random source",
        .read = read_random,
    };
    if (attachDevice(&randomDevice) != 0)
        log_error(plfBoot, "ES1: unable to attach /dev/urandom");
    file_use_linux_binary_semantics(true);
    file_use_native_directories(true);
    graphics_use_window_thread();
}

void es1_prepare_storage(const char *const directories[], size_t count)
{
    for (size_t index = 0; index < count; ++index)
    {
        if (CreateDirectoryA(directories[index], NULL))
            continue;
        DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS)
            log_warn(plfBoot, "ES1: cannot create %s (%lu)", directories[index], error);
    }
}

static int monitor_system(const char *command)
{
    int status = monitorCommand ? monitorCommand(command) : -1;
    if (status >= 0)
        return status;
    log_warn(plfBridges, "ES1 guest system command unavailable: %s", command);
    return 127 << 8;
}

/* The monitor reads these small Arcade Linux responses as streams. */
static FILE *open_text_stream(const char *text)
{
    int pipeEnds[2];
    if (_pipe(pipeEnds, 512, _O_BINARY | _O_NOINHERIT) < 0)
        return NULL;

    unsigned length = (unsigned)strlen(text);
    bool written = _write(pipeEnds[1], text, length) == (int)length;
    _close(pipeEnds[1]);
    FILE *stream = written ? _fdopen(pipeEnds[0], "rb") : NULL;
    if (!stream)
        _close(pipeEnds[0]);
    return stream;
}

static FILE *monitor_fopen(const char *path, const char *mode)
{
    if (path && mode && mode[0] == 'r' && strcmp(path, "/etc/default/rcS") == 0)
        return open_text_stream("UTC=yes\n");
    return hook_fopen(path, mode);
}

/* The WMMT4 terminal pings its Wi-Fi router through the monitor
 * ("/bin/ping -nq -c <count> -w <seconds> <address>"). The router is treated as present, so every
 * packet is answered. The text is the summary of the Linux ping; the monitor looks for "packet",
 * "loss" and "/avg/max/mdev" in it. The times are made up (推測: the monitor's reading of the numbers
 * was not traced). */
static FILE *open_ping_summary(const char *arguments)
{
    unsigned count = 0, seconds = 0;
    char address[16] = "";
    if (sscanf(arguments, "-nq -c %u -w %u %15[0-9.]", &count, &seconds, address) != 3 || count == 0 || count > 100)
        return NULL;

    char text[400];
    snprintf(text, sizeof(text),
             "PING %s (%s) 56(84) bytes of data.\n\n--- %s ping statistics ---\n"
             "%u packets transmitted, %u received, 0%% packet loss, time %ums\n"
             "rtt min/avg/max/mdev = 1.000/1.000/1.000/0.000 ms\n",
             address, address, address, count, count, (count - 1) * 1000);
    return open_text_stream(text);
}

static FILE *monitor_popen(const char *command, const char *mode)
{
    static const char ping[] = "LANG=C;/usr/bin/sudo /bin/ping ";
    log_debug(plfBridges, "ES1 monitor command: %s", command ? command : "(null)");
    if (!command || !mode || strcmp(mode, "r") != 0)
        return NULL;
    /* Windows supplies the wall clock; the Arcade Linux NTP daemon is absent. */
    if (strcmp(command, "LANG=C;/usr/bin/sudo /etc/init.d/ntp stop 2>&1") == 0)
        return open_text_stream("Stopping NTP server: ntpd.\n");
    if (strncmp(command, ping, sizeof(ping) - 1) == 0)
        return open_ping_summary(command + sizeof(ping) - 1);
    return NULL;
}

static int monitor_pclose(FILE *stream)
{
    return stream ? fclose(stream) : -1;
}

void es1_enable_monitor(int (*handle_command)(const char *command))
{
    guest_process_enable_replay();
    monitorCommand = handle_command;
    libc_set_system_handler(monitor_system);
    if (guest_process_is_replay())
    {
        elf_interpose_import("fopen", monitor_fopen);
        elf_interpose_import("fopen64", monitor_fopen);
        elf_interpose_import("popen", monitor_popen);
        elf_interpose_import("pclose", monitor_pclose);
    }
}
