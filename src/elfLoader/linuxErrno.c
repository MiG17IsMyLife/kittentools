/*
 * errno numbers and messages as the guest's glibc (Linux i386) has them.
 *
 * The messages are glibc's own, taken from glibc 2.43; glibc only ever
 * reworded a few of them (older releases say "Stale NFS file handle" for
 * ESTALE).
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <stdio.h>
#include <string.h>

#include "linuxErrno.h"
#include "symbol.h"

int linux_errno_from_winsock(int wsaError)
{
    switch (wsaError)
    {
    case WSA_NOT_ENOUGH_MEMORY: return LINUX_ENOMEM;
    case WSAEINTR: return LINUX_EINTR;
    case WSAEBADF: return LINUX_EBADF;
    case WSAEACCES: return LINUX_EACCES;
    case WSAEFAULT: return LINUX_EFAULT;
    case WSAEINVAL: return LINUX_EINVAL;
    case WSAEMFILE: return LINUX_EMFILE;
    case WSAEWOULDBLOCK: return LINUX_EAGAIN;
    case WSAEINPROGRESS: return LINUX_EINPROGRESS;
    case WSAEALREADY: return LINUX_EALREADY;
    case WSAENOTSOCK: return LINUX_ENOTSOCK;
    case WSAEDESTADDRREQ: return LINUX_EDESTADDRREQ;
    case WSAEMSGSIZE: return LINUX_EMSGSIZE;
    case WSAEPROTOTYPE: return LINUX_EPROTOTYPE;
    case WSAENOPROTOOPT: return LINUX_ENOPROTOOPT;
    case WSAEPROTONOSUPPORT: return LINUX_EPROTONOSUPPORT;
    case WSAESOCKTNOSUPPORT: return LINUX_ESOCKTNOSUPPORT;
    case WSAEOPNOTSUPP: return LINUX_EOPNOTSUPP;
    case WSAEPFNOSUPPORT: return LINUX_EPFNOSUPPORT;
    case WSAEAFNOSUPPORT: return LINUX_EAFNOSUPPORT;
    case WSAEADDRINUSE: return LINUX_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return LINUX_EADDRNOTAVAIL;
    case WSAENETDOWN: return LINUX_ENETDOWN;
    case WSAENETUNREACH: return LINUX_ENETUNREACH;
    case WSAENETRESET: return LINUX_ENETRESET;
    case WSAECONNABORTED: return LINUX_ECONNABORTED;
    case WSAECONNRESET: return LINUX_ECONNRESET;
    case WSAENOBUFS: return LINUX_ENOBUFS;
    case WSAEISCONN: return LINUX_EISCONN;
    case WSAENOTCONN: return LINUX_ENOTCONN;
    case WSAESHUTDOWN: return LINUX_ESHUTDOWN;
    case WSAETOOMANYREFS: return LINUX_ETOOMANYREFS;
    case WSAETIMEDOUT: return LINUX_ETIMEDOUT;
    case WSAECONNREFUSED: return LINUX_ECONNREFUSED;
    case WSAELOOP: return LINUX_ELOOP;
    case WSAENAMETOOLONG: return LINUX_ENAMETOOLONG;
    case WSAEHOSTDOWN: return LINUX_EHOSTDOWN;
    case WSAEHOSTUNREACH: return LINUX_EHOSTUNREACH;
    case WSAENOTEMPTY: return LINUX_ENOTEMPTY;
    case WSAEUSERS: return LINUX_EUSERS;
    case WSAEDQUOT: return LINUX_EDQUOT;
    case WSAESTALE: return LINUX_ESTALE;
    case WSAEREMOTE: return LINUX_EREMOTE;
    case WSA_OPERATION_ABORTED:
    case WSAECANCELLED: return LINUX_ECANCELED;
    default: return LINUX_EINVAL;
    }
}

static const char *const messages[] = {
    /*   0 */ "Success",
    /*   1 */ "Operation not permitted",
    /*   2 */ "No such file or directory",
    /*   3 */ "No such process",
    /*   4 */ "Interrupted system call",
    /*   5 */ "Input/output error",
    /*   6 */ "No such device or address",
    /*   7 */ "Argument list too long",
    /*   8 */ "Exec format error",
    /*   9 */ "Bad file descriptor",
    /*  10 */ "No child processes",
    /*  11 */ "Resource temporarily unavailable",
    /*  12 */ "Cannot allocate memory",
    /*  13 */ "Permission denied",
    /*  14 */ "Bad address",
    /*  15 */ "Block device required",
    /*  16 */ "Device or resource busy",
    /*  17 */ "File exists",
    /*  18 */ "Invalid cross-device link",
    /*  19 */ "No such device",
    /*  20 */ "Not a directory",
    /*  21 */ "Is a directory",
    /*  22 */ "Invalid argument",
    /*  23 */ "Too many open files in system",
    /*  24 */ "Too many open files",
    /*  25 */ "Inappropriate ioctl for device",
    /*  26 */ "Text file busy",
    /*  27 */ "File too large",
    /*  28 */ "No space left on device",
    /*  29 */ "Illegal seek",
    /*  30 */ "Read-only file system",
    /*  31 */ "Too many links",
    /*  32 */ "Broken pipe",
    /*  33 */ "Numerical argument out of domain",
    /*  34 */ "Numerical result out of range",
    /*  35 */ "Resource deadlock avoided",
    /*  36 */ "File name too long",
    /*  37 */ "No locks available",
    /*  38 */ "Function not implemented",
    /*  39 */ "Directory not empty",
    /*  40 */ "Too many levels of symbolic links",
    /*  41 */ NULL,
    /*  42 */ "No message of desired type",
    /*  43 */ "Identifier removed",
    /*  44 */ "Channel number out of range",
    /*  45 */ "Level 2 not synchronized",
    /*  46 */ "Level 3 halted",
    /*  47 */ "Level 3 reset",
    /*  48 */ "Link number out of range",
    /*  49 */ "Protocol driver not attached",
    /*  50 */ "No CSI structure available",
    /*  51 */ "Level 2 halted",
    /*  52 */ "Invalid exchange",
    /*  53 */ "Invalid request descriptor",
    /*  54 */ "Exchange full",
    /*  55 */ "No anode",
    /*  56 */ "Invalid request code",
    /*  57 */ "Invalid slot",
    /*  58 */ NULL,
    /*  59 */ "Bad font file format",
    /*  60 */ "Device not a stream",
    /*  61 */ "No data available",
    /*  62 */ "Timer expired",
    /*  63 */ "Out of streams resources",
    /*  64 */ "Machine is not on the network",
    /*  65 */ "Package not installed",
    /*  66 */ "Object is remote",
    /*  67 */ "Link has been severed",
    /*  68 */ "Advertise error",
    /*  69 */ "Srmount error",
    /*  70 */ "Communication error on send",
    /*  71 */ "Protocol error",
    /*  72 */ "Multihop attempted",
    /*  73 */ "RFS specific error",
    /*  74 */ "Bad message",
    /*  75 */ "Value too large for defined data type",
    /*  76 */ "Name not unique on network",
    /*  77 */ "File descriptor in bad state",
    /*  78 */ "Remote address changed",
    /*  79 */ "Can not access a needed shared library",
    /*  80 */ "Accessing a corrupted shared library",
    /*  81 */ ".lib section in a.out corrupted",
    /*  82 */ "Attempting to link in too many shared libraries",
    /*  83 */ "Cannot exec a shared library directly",
    /*  84 */ "Invalid or incomplete multibyte or wide character",
    /*  85 */ "Interrupted system call should be restarted",
    /*  86 */ "Streams pipe error",
    /*  87 */ "Too many users",
    /*  88 */ "Socket operation on non-socket",
    /*  89 */ "Destination address required",
    /*  90 */ "Message too long",
    /*  91 */ "Protocol wrong type for socket",
    /*  92 */ "Protocol not available",
    /*  93 */ "Protocol not supported",
    /*  94 */ "Socket type not supported",
    /*  95 */ "Operation not supported",
    /*  96 */ "Protocol family not supported",
    /*  97 */ "Address family not supported by protocol",
    /*  98 */ "Address already in use",
    /*  99 */ "Cannot assign requested address",
    /* 100 */ "Network is down",
    /* 101 */ "Network is unreachable",
    /* 102 */ "Network dropped connection on reset",
    /* 103 */ "Software caused connection abort",
    /* 104 */ "Connection reset by peer",
    /* 105 */ "No buffer space available",
    /* 106 */ "Transport endpoint is already connected",
    /* 107 */ "Transport endpoint is not connected",
    /* 108 */ "Cannot send after transport endpoint shutdown",
    /* 109 */ "Too many references: cannot splice",
    /* 110 */ "Connection timed out",
    /* 111 */ "Connection refused",
    /* 112 */ "Host is down",
    /* 113 */ "No route to host",
    /* 114 */ "Operation already in progress",
    /* 115 */ "Operation now in progress",
    /* 116 */ "Stale file handle",
    /* 117 */ "Structure needs cleaning",
    /* 118 */ "Not a XENIX named type file",
    /* 119 */ "No XENIX semaphores available",
    /* 120 */ "Is a named type file",
    /* 121 */ "Remote I/O error",
    /* 122 */ "Disk quota exceeded",
    /* 123 */ "No medium found",
    /* 124 */ "Wrong medium type",
    /* 125 */ "Operation canceled",
    /* 126 */ "Required key not available",
    /* 127 */ "Key has expired",
    /* 128 */ "Key has been revoked",
    /* 129 */ "Key was rejected by service",
    /* 130 */ "Owner died",
    /* 131 */ "State not recoverable",
    /* 132 */ "Operation not possible due to RF-kill",
    /* 133 */ "Memory page has hardware error",
};

static const char *known_message(int errnum)
{
    if (errnum < 0 || (size_t)errnum >= sizeof(messages) / sizeof(messages[0]))
        return NULL;
    return messages[errnum];
}

static char *glibc_strerror(int errnum)
{
    static _Thread_local char unknown[32];
    const char *message = known_message(errnum);
    if (message)
        return (char *)message;
    snprintf(unknown, sizeof(unknown), "Unknown error %d", errnum);
    return unknown;
}

/* glibc's default strerror_r is the GNU one: a known message is returned
   without touching buf, an unknown number is written into buf. */
static char *glibc_strerror_r(int errnum, char *buf, size_t len)
{
    const char *message = known_message(errnum);
    if (message)
        return (char *)message;
    if (buf && len)
        snprintf(buf, len, "Unknown error %d", errnum);
    return buf;
}

/* The POSIX strerror_r: EINVAL for an unknown number, ERANGE when buf is
   too short; buf holds as much of the message as fits either way. */
static int glibc_xpg_strerror_r(int errnum, char *buf, size_t len)
{
    const char *message = known_message(errnum);
    if (!message)
    {
        if (buf && len)
            snprintf(buf, len, "Unknown error %d", errnum);
        return LINUX_EINVAL;
    }
    size_t length = strlen(message);
    if (buf && len)
    {
        size_t copied = length < len - 1 ? length : len - 1;
        memcpy(buf, message, copied);
        buf[copied] = '\0';
    }
    return len <= length ? LINUX_ERANGE : 0;
}

void linux_errno_init(void)
{
    symbol_register("strerror", glibc_strerror, NULL);
    symbol_register("strerror_r", glibc_strerror_r, NULL);
    symbol_register("__xpg_strerror_r", glibc_xpg_strerror_r, NULL);
}
