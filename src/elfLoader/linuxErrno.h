#pragma once

/*
 * errno as the guest's glibc (Linux i386) numbers it.
 *
 * The guest reads errno through __errno_location, which is the host CRT's
 * errno. Values 1-34 are the same on both sides; above that the MinGW CRT
 * numbers differ from Linux, so bridges that report socket errors store
 * these Linux values.
 */
enum
{
    LINUX_EPERM = 1,
    LINUX_EINTR = 4,
    LINUX_EBADF = 9,
    LINUX_EAGAIN = 11,
    LINUX_ENOMEM = 12,
    LINUX_EACCES = 13,
    LINUX_EFAULT = 14,
    LINUX_EINVAL = 22,
    LINUX_EMFILE = 24,
    LINUX_EPIPE = 32,
    LINUX_ERANGE = 34,
    LINUX_ENAMETOOLONG = 36,
    LINUX_ENOTEMPTY = 39,
    LINUX_ELOOP = 40,
    LINUX_EREMOTE = 66,
    LINUX_EUSERS = 87,
    LINUX_ENOTSOCK = 88,
    LINUX_EDESTADDRREQ = 89,
    LINUX_EMSGSIZE = 90,
    LINUX_EPROTOTYPE = 91,
    LINUX_ENOPROTOOPT = 92,
    LINUX_EPROTONOSUPPORT = 93,
    LINUX_ESOCKTNOSUPPORT = 94,
    LINUX_EOPNOTSUPP = 95,
    LINUX_EPFNOSUPPORT = 96,
    LINUX_EAFNOSUPPORT = 97,
    LINUX_EADDRINUSE = 98,
    LINUX_EADDRNOTAVAIL = 99,
    LINUX_ENETDOWN = 100,
    LINUX_ENETUNREACH = 101,
    LINUX_ENETRESET = 102,
    LINUX_ECONNABORTED = 103,
    LINUX_ECONNRESET = 104,
    LINUX_ENOBUFS = 105,
    LINUX_EISCONN = 106,
    LINUX_ENOTCONN = 107,
    LINUX_ESHUTDOWN = 108,
    LINUX_ETOOMANYREFS = 109,
    LINUX_ETIMEDOUT = 110,
    LINUX_ECONNREFUSED = 111,
    LINUX_EHOSTDOWN = 112,
    LINUX_EHOSTUNREACH = 113,
    LINUX_EALREADY = 114,
    LINUX_EINPROGRESS = 115,
    LINUX_ESTALE = 116,
    LINUX_EDQUOT = 122,
    LINUX_ECANCELED = 125,
};

/* The Linux errno for a Winsock error code. */
int linux_errno_from_winsock(int wsaError);

/* Registers glibc's strerror, strerror_r and __xpg_strerror_r. */
void linux_errno_init(void);
