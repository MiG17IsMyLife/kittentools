#pragma once

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <wchar.h>
#include <sys/types.h>
#include <windows.h>
#include <locale.h>

struct tm32
{
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
    int32_t tm_gmtoff;
    uint32_t tm_zone;
};

struct linux_timespec
{
    int32_t tv_sec;
    int32_t tv_nsec;
};

struct linux_sigaction
{
    void (*sa_handler)(int);
    uint32_t sa_mask;
    int sa_flags;
    void (*sa_restorer)(void);
};

void libcBridge_initBridges(void);

typedef int (*SystemCommandHandler)(const char *command);
void libc_set_system_handler(SystemCommandHandler handler);

/* WMMT3: local wall time served as UTC. */
void libc_use_local_time_as_utc(bool on);

int32_t libc_wall_clock_offset(void);

/* The guest's wchar_t has 32 bits. Shared with the locale variants in libcExtra.c. */
int hook_vfprintf(void *stream, const char *format, va_list args);
struct linux_utimbuf;
int hook_utime(const char *filename, const struct linux_utimbuf *times);
int hook_wcscoll(const uint32_t *s1, const uint32_t *s2);
size_t hook_wcsxfrm(uint32_t *dst, const uint32_t *src, size_t n);
size_t hook_wcsftime(uint32_t *s, size_t maxsize, const uint32_t *format, const struct tm *timeptr);