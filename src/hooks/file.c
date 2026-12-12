#include <winsock2.h>
#include <dirent.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <io.h>
#include <string.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <unistd.h>
#include <direct.h>
#include <shlwapi.h>
#include "../config/config.h"
#include "../graphics/frameStall.h"
#include "../graphics/gpuCompat.h"
#include "../elfLoader/graphics.h"
#include "../elfLoader/linuxEvents.h"
#include "../elfLoader/network.h"
#include "../log/log.h"
#include "file.h"
#include "network.h"
#include "../devices/device.h"

static const char *redirected_path(const char *pathname);
static const FileObserver *g_observer;
static bool g_nativeDirectories;
static bool g_writableFd[2048];
static SRWLOCK g_writableFdLock = SRWLOCK_INIT;

static void track_writable_fd(int fd, bool writable)
{
    if (!g_nativeDirectories || (unsigned)fd >= sizeof(g_writableFd) / sizeof(*g_writableFd))
        return;
    AcquireSRWLockExclusive(&g_writableFdLock);
    g_writableFd[fd] = writable;
    ReleaseSRWLockExclusive(&g_writableFdLock);
}

void hook_sync(void)
{
    fflush(NULL);
    AcquireSRWLockShared(&g_writableFdLock);
    for (size_t fd = 0; fd < sizeof(g_writableFd) / sizeof(*g_writableFd); ++fd)
        if (g_writableFd[fd])
            _commit((int)fd);
    ReleaseSRWLockShared(&g_writableFdLock);
}

#define REAL_FUNC(name) name
#define HOOK_FILE_NAME "NUL"

static int LinuxFlagsToWindowsFlags(int flags)
{
    int winFlags = 0x8000; // _O_BINARY

    //
    // access mode
    //
    switch (flags & 0x3)
    {
        case 0x0:
            winFlags |= 0x0000; // _O_RDONLY
            break;

        case 0x1:
            winFlags |= 0x0001; // _O_WRONLY
            break;

        case 0x2:
            winFlags |= 0x0002; // _O_RDWR
            break;

        default:
            winFlags |= 0x0000;
            break;
    }

    //
    // O_CREAT
    //
    if (flags & 0x40)
        winFlags |= 0x0100;

    //
    // O_EXCL
    //
    if (flags & 0x80)
        winFlags |= 0x0400;

    //
    // O_TRUNC
    //
    if (flags & 0x200)
        winFlags |= 0x0200;

    //
    // O_APPEND
    //
    if (flags & 0x400)
        winFlags |= 0x0008;

    return winFlags;
}

const char *mapGuestTmpPath(const char *path, char buffer[KITTEN_PATH_MAX])
{
    if (path && (strncmp(path, "/tmp/", 5) == 0 || strncmp(path, "/var/tmp/", 9) == 0))
    {
        getKittenPath(path, buffer);
        return buffer;
    }
    return path;
}

void getKittenPath(const char *originalPath, char *targetPath)
{
    char targetDir[512];
    if (strncmp(originalPath, "./", 2) == 0) {
        snprintf(targetPath, 512, "./kitten/%s", originalPath + 2);
    } else if (originalPath[0] == '/') {
        snprintf(targetPath, 512, "kitten/%s", originalPath + 1);
    }
    else {
        snprintf(targetPath, 512, "kitten/%s", originalPath);
    }
    
    strcpy(targetDir, targetPath);
    char *lastSlash = strrchr(targetDir, '/');
    if (lastSlash != NULL) {
        *lastSlash = '\0'; 
        
        char tempDir[512];
        char *pos = targetDir;
        bool isAbsolutePath = (targetDir[0] == '/');
        
        if (isAbsolutePath) {
            strcpy(tempDir, "/");
            pos++;
        } else {
            strcpy(tempDir, "");
        }
        
        char *slash;
         
        while ((slash = strchr(pos, '/')) != NULL) {
            *slash = '\0';
            
            if (strlen(tempDir) > 0 && tempDir[strlen(tempDir)-1] != '/') {
                strcat(tempDir, "/");
            }
            strcat(tempDir, pos);           
            _mkdir(tempDir);
            
            *slash = '/';
            pos = slash + 1;
        }
        
        _mkdir(targetDir);
    }     
}

int hook_mkdir(const char *path, mode_t mode)
{
    if (g_nativeDirectories)
    {
        char buffer[KITTEN_PATH_MAX];
        return _mkdir(mapGuestTmpPath(path, buffer));
    }
    if (strncmp(path, "/tmp", 4) == 0)
    {
        path += 1;
    }

    char winPath[MAX_PATH];
    getKittenPath(path, winPath);
    return _mkdir(winPath);
}

void file_use_native_directories(bool enable)
{
    g_nativeDirectories = enable;
}

static int open_path(const char *pathname, int flags, int mode)
{
    int fd = 0;
    char *path = (char *)pathname;
    char winPath[MAX_PATH];
    DeviceDescriptor* device = NULL;

    int (*_open)(const char *pathname, int flags, ...) = REAL_FUNC(open);

    flags = LinuxFlagsToWindowsFlags(flags);
    device = getDeviceByPath(pathname);
    if (device)
    {
        fd = (flags & _O_CREAT) ? _open(device->redirectPoint, flags, mode) : _open(device->redirectPoint, flags);
        int error = fd < 0 ? errno : 0;
        if (fd >= 0)
            device->fd = fd;
        log_debug(plfHooks, "open: %s (%s) -> %d (errno %d)", pathname, device->name, fd, error);
        errno = error;
        return fd;
    }

    const char *redirect = redirected_path(pathname);
    if (redirect)
        path = (char *)redirect;

    char mappedPath[KITTEN_PATH_MAX];
    const char *mapped = file_mapped_directory_path(pathname, mappedPath);
    if (mapped)
        path = (char *)mapped;

    if (strncmp(pathname, "/tmp/", 5) == 0)
    {
        getKittenPath(pathname, winPath);
        path = winPath;
    }
    
    int opened = (flags & _O_CREAT) ? _open(path, flags, mode) : _open(path, flags);
    if (flags & (_O_WRONLY | _O_RDWR))
        track_writable_fd(opened, true);
    if (g_observer && opened >= 0)
        g_observer->opened(pathname, opened, NULL);
    return opened;
}

int hook_open(const char *pathname, int flags, ...)
{
    int mode = 0;
    if (flags & 0x40)
    {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    uint64_t started = frameStall_begin();
    int fd = open_path(pathname, flags, mode);
    frameStall_end(STALL_FILE_OPEN, started, 0, pathname);
    return fd;
}

int hook_close(int fd)
{
    int eventResult;
    if (linux_events_close(fd, &eventResult))
        return eventResult;
    track_writable_fd(fd, false);

    int (*_close)(int fd) = REAL_FUNC(close);

    /* Or a reused descriptor would be routed to the board. */
    DeviceDescriptor *device = getDevice(fd);
    if (device)
    {
        if (device->close)
            device->close(fd);
        device->fd = -1;
    }
    else if (g_observer)
        g_observer->closed(fd, NULL);

    return _close(fd);
}

static bool g_linuxBinaryFiles = false;

/* Linux has no text mode; 0x1A would end a text-mode read. */
static const char *stream_mode(const char *mode, char buffer[16])
{
    if (g_linuxBinaryFiles && mode && !strchr(mode, 'b') && strlen(mode) + 2 <= 16)
    {
        snprintf(buffer, 16, "%sb", mode);
        return buffer;
    }
    return mode;
}

int hook_open64(const char *pathname, int flags, ...)
{
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);

    return hook_open(pathname, flags, mode);
}

static FILE *open_stream(const char *restrict pathname, const char *restrict mode, void *address)
{
    char newPath[KITTEN_PATH_MAX];
    char *path = (char *)pathname;
    FILE *(*_fopen)(const char *restrict pathname, const char *restrict mode) = REAL_FUNC(fopen);
    
    static BOOL warning = false;

    if (!strcmp(pathname, "/var/tmp/warning"))
    {
        if (warning)
            return _fopen("NUL", mode);
        warning = true;
        return 0;
    }

    /* Reject cached NVIDIA assembly so the game asks Cg to compile the
     * original source for the portable ARB profiles (same refusal as
     * LinuxLoader's sharedFopen). */
    if (gpuCompat_on(GPU_COMPAT_SKIP_ASM_CACHE) &&
        (strstr(pathname, "asm_lbg") != NULL || strstr(pathname, "asm_gl") != NULL))
        return 0;
    
    path = (char *)mapGuestTmpPath(pathname, newPath);
    const char *redirect = redirected_path(pathname);
    if (redirect)
        path = (char *)redirect;

    char mappedPath[KITTEN_PATH_MAX];
    const char *mapped = file_mapped_directory_path(pathname, mappedPath);
    if (mapped)
        path = (char *)mapped;

    char binaryMode[16];
    mode = stream_mode(mode, binaryMode);

    log_debug(plfHooks, "fopen: %s (as %s) with mode %s at %p", pathname, path, mode, address);
    FILE *stream = _fopen(path, mode);
    if (stream && (mode[0] != 'r' || strchr(mode, '+')))
        track_writable_fd(_fileno(stream), true);
    if (g_observer && stream)
        g_observer->opened(pathname, -1, stream);
    return stream;
}

FILE *hook_fopen(const char *restrict pathname, const char *restrict mode)
{
    uint64_t started = frameStall_begin();
    FILE *stream = open_stream(pathname, mode, __builtin_return_address(0));
    frameStall_end(STALL_FILE_OPEN, started, 0, pathname);
    return stream;
}

FILE *hook_fdopen(int fd, const char *mode)
{
    char binaryMode[16];
    return fdopen(fd, stream_mode(mode, binaryMode));
}

#define MAX_PATH_REDIRECTS 8
static struct { char guest[128]; char host[MAX_PATH]; } g_pathRedirects[MAX_PATH_REDIRECTS];
static int g_pathRedirectCount;

void file_set_observer(const FileObserver *observer)
{
    g_observer = observer;
}

void file_redirect_path(const char *guestPath, const char *hostPath)
{
    if (g_pathRedirectCount >= MAX_PATH_REDIRECTS)
        return;
    snprintf(g_pathRedirects[g_pathRedirectCount].guest, sizeof(g_pathRedirects[0].guest), "%s", guestPath);
    snprintf(g_pathRedirects[g_pathRedirectCount].host, sizeof(g_pathRedirects[0].host), "%s", hostPath);
    g_pathRedirectCount++;
}

static const char *redirected_path(const char *pathname)
{
    for (int i = 0; i < g_pathRedirectCount; i++)
        if (pathname && strcmp(pathname, g_pathRedirects[i].guest) == 0)
            return g_pathRedirects[i].host;
    return NULL;
}

/*
 * Guest directories served from a host directory, for cabinet OS files that a
 * game reads (for example the CA store under /etc/ssl/certs/). Only games that
 * register a directory are affected.
 */
#define MAX_DIRECTORY_MAPS 4

struct directory_map
{
    char guest[128];    /* absolute, ends with '/' */
    char host[MAX_PATH]; /* absolute, ends with a separator */
};

static struct directory_map g_directoryMaps[MAX_DIRECTORY_MAPS];
static int g_directoryMapCount;

bool file_map_directory(const char *guestDirectory, const char *hostDirectory)
{
    if (g_directoryMapCount >= MAX_DIRECTORY_MAPS)
        return false;
    struct directory_map *map = &g_directoryMaps[g_directoryMapCount];

    size_t guestLength = strlen(guestDirectory);
    if (guestLength == 0 || guestLength >= sizeof(map->guest) || guestDirectory[0] != '/' ||
        guestDirectory[guestLength - 1] != '/')
        return false;

    /* Absolute, so a later chdir by the guest does not move it. */
    if (!_fullpath(map->host, hostDirectory, sizeof(map->host)))
        return false;
    size_t hostLength = strlen(map->host);
    if (map->host[hostLength - 1] != '\\' && map->host[hostLength - 1] != '/')
    {
        if (hostLength + 1 >= sizeof(map->host))
            return false;
        strcat(map->host, "\\");
    }

    strcpy(map->guest, guestDirectory);
    g_directoryMapCount++;
    return true;
}

/* True when a relative path climbs out of where it starts. */
static bool leaves_directory(const char *relativePath)
{
    const char *component = relativePath;
    while (*component)
    {
        size_t length = strcspn(component, "/");
        if (length == 2 && component[0] == '.' && component[1] == '.')
            return true;
        component += length;
        while (*component == '/')
            component++;
    }
    return false;
}

const char *file_mapped_directory_path(const char *pathname, char buffer[KITTEN_PATH_MAX])
{
    if (!pathname)
        return NULL;
    for (int i = 0; i < g_directoryMapCount; i++)
    {
        const struct directory_map *map = &g_directoryMaps[i];
        size_t guestLength = strlen(map->guest);
        if (strncmp(pathname, map->guest, guestLength) != 0)
            continue;
        const char *rest = pathname + guestLength;
        /* "/etc/ssl/certs/../x" is not inside the directory on Linux either. */
        if (leaves_directory(rest))
            return NULL;
        int written = snprintf(buffer, KITTEN_PATH_MAX, "%s%s", map->host, rest);
        if (written < 0 || written >= KITTEN_PATH_MAX)
            return NULL;
        return buffer;
    }
    return NULL;
}

void file_use_linux_binary_semantics(bool enable)
{
    g_linuxBinaryFiles = enable;
}

FILE *hook_fopen64(const char *pathname, const char *mode)
{
    FILE *(*_fopen64)(const char *restrict pathname, const char *restrict mode) = REAL_FUNC(fopen64);
    return _fopen64(pathname, mode);
}

int hook_fclose(FILE *stream)
{
    int (*_fclose)(FILE *stream) = REAL_FUNC(fclose);
    if (g_nativeDirectories && stream)
        track_writable_fd(_fileno(stream), false);
    if (g_observer && stream)
        g_observer->closed(-1, stream);
    return _fclose(stream);
}

char *hook_fgets(char *str, int n, FILE *stream)
{
    char *(*_fgets)(char *str, int n, FILE *stream) = REAL_FUNC(fgets);

    return _fgets(str, n, stream);
}

ssize_t hook_read(int fd, void *buf, size_t count)
{
    ssize_t eventResult;
    if (linux_events_read(fd, buf, count, &eventResult))
        return eventResult;

    /* On Linux, read on a socket is recv without flags. */
    if (guest_socket_handle(fd) != INVALID_SOCKET)
        return hook_recv(fd, buf, (int)count, 0);

    int (*_read)(int fd, void *buf, size_t count) = REAL_FUNC(read);
    DeviceDescriptor *device = getDevice(fd);

    if (device && device->read)
        return device->read(fd, buf, count);

    long long offset = g_observer ? _lseeki64(fd, 0, SEEK_CUR) : 0;
    uint64_t started = frameStall_begin();
    int got = _read(fd, buf, count);
    frameStall_end(STALL_FILE_READ, started, got > 0 ? (uint64_t)got : 0, NULL);
    if (g_observer && got > 0)
        g_observer->read(fd, NULL, offset, (size_t)got);
    return got;
}

size_t hook_fread(void *buf, size_t size, size_t count, FILE *stream)
{
    size_t (*_fread)(void *buf, size_t size, size_t count, FILE *stream) = REAL_FUNC(fread);

    long long offset = g_observer ? _ftelli64(stream) : 0;
    uint64_t started = frameStall_begin();
    size_t got = _fread(buf, size, count, stream);
    frameStall_end(STALL_FILE_READ, started, (uint64_t)got * size, NULL);
    if (g_observer && got > 0)
        g_observer->read(-1, stream, offset, got * size);
    return got;
}

long int hook_ftell(FILE *stream)
{
    long int (*_ftell)(FILE *stream) = REAL_FUNC(ftell);

    return _ftell(stream);
}

int hook_fseek(FILE *stream, long int offset, int whence)
{
    int (*_fseek)(FILE *stream, long int offset, int whence) = REAL_FUNC(fseek);

    return _fseek(stream, offset, whence);
}

void hook_rewind(FILE *stream)
{
    void (*_rewind)(FILE *stream) = REAL_FUNC(rewind);
    _rewind(stream);
}

ssize_t hook_write(int fd, const void *buf, size_t count)
{
    ssize_t eventResult;
    if (linux_events_write(fd, buf, count, &eventResult))
        return eventResult;

    /* On Linux, write on a socket is send without flags. */
    if (guest_socket_handle(fd) != INVALID_SOCKET)
        return hook_send(fd, buf, (int)count, 0);

    int (*_write)(int fd, const void *buf, size_t count) = REAL_FUNC(write);

    DeviceDescriptor *device = getDevice(fd);
    
    if (device && device->write)
        return device->write(fd, buf, count);

    return _write(fd, buf, count);
}

int hook_ioctl(int fd, unsigned long int request, ...)
{
    va_list args;
    va_start(args, request);
    void *argp = va_arg(args, void *);
    va_end(args);

    DeviceDescriptor *device = getDevice(fd);

    // system device ioctl
    if (device && device->ioctl)
        device->ioctl(fd, request, argp);

    if (request == SIOCGIFFLAGS || request == SIOCGIFADDR || request == SIOCGIFNETMASK)
        return handleNetworkIoctl(fd, request, argp);
    if (request == 0x8927 && guest_socket_handle(fd) != INVALID_SOCKET) /* SIOCGIFHWADDR */
        return guest_network_hardware_address(argp);
    if (request == GUEST_FIONBIO || request == GUEST_FIONREAD) {
        SOCKET socket = guest_socket_handle(fd);
        if (socket != INVALID_SOCKET)
            return guest_socket_ioctl(socket, request, argp);
    }
    return 0;
}
