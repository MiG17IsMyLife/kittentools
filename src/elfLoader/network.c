#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mstcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include "network.h"
#include "linuxEvents.h"
#include "linuxErrno.h"
#include "symbol.h"
#include "../log/log.h"
#include "../hooks/network.h"
#include "../hooks/file.h"
#include "../devices/device.h"

unsigned long hook_inet_addr(const char *cp);
int hook_inet_aton(const char *cp, struct in_addr *inp);
int hook_inet_pton(int af, const char *src, void *dst);
char *hook_inet_ntoa(struct in_addr in);
uint16_t hook_ntohs(uint16_t netshort);
uint16_t hook_htons(uint16_t hostshort);
uint32_t hook_ntohl(uint32_t netlong);
uint32_t hook_htonl(uint32_t hostlong);
int hook_inet_aton(const char *cp, struct in_addr *inp);
int hook_socket(int af, int type, int protocol);
int hook_connect(int fd, const struct sockaddr *name, int namelen);
int hook_bind(int fd, const struct sockaddr *name, int namelen);
int hook_listen(int fd, int backlog);
int hook_accept(int fd, struct sockaddr *addr, int *addrlen);
int hook_recv(int fd, char *buf, int len, int flags);
int hook_send(int fd, const char *buf, int len, int flags);
int hook_recvfrom(int fd, char *buf, int len, int flags, struct sockaddr *from, int *fromlen);
int hook_sendto(int fd, const char *buf, int len, int flags, const struct sockaddr *to, int tolen);
int hook_setsockopt(int fd, int level, int optname, const char *optval, int optlen);
int hook_getsockopt(int fd, int level, int optname, char *optval, int *optlen);
int hook_net_close(int fd);
int hook_select(int nfds, linux_fd_set *readfds, linux_fd_set *writefds, linux_fd_set *exceptfds, struct timeval *timeout);
int hook_shutdown(int fd, int how);
int hook_Gethostbyname_r(const char *name, struct linux_hostent *ret, char *buf, size_t buflen, struct linux_hostent **result, int *h_errnop);
int hook_Gethostbyaddr_r(const void *addr, int len, int type, void *ret, char *buf, size_t buflen, void **result,
                          int *h_errnop);
struct linux_hostent *hook_Gethostbyname(const char *name);
struct linux_hostent *hook_Gethostbyaddr(const void *addr, int len, int type);
struct linux_msghdr;
struct linux_servent;
int hook_getsockname(int fd, struct sockaddr *addr, int *addrlen);
int hook_getpeername(int fd, struct sockaddr *addr, int *addrlen);
int hook_sendmsg(int fd, const struct linux_msghdr *msg, int flags);
int hook_recvmsg(int fd, struct linux_msghdr *msg, int flags);
const char *hook_inet_ntop(int af, const void *src, char *dst, uint32_t size);
struct linux_servent *hook_getservbyname(const char *name, const char *proto);
#define LINUX_FD_ZERO(set) do { \
    unsigned int __i; \
    for (__i = 0; __i < (MAX_FD_SIZE / LINUX_NFDBITS); __i++) { \
        (set)->fds_bits[__i] = 0; \
    } \
} while (0)
#define LINUX_FD_SET(fd, set) do { \
    if ((fd) >= 0 && (fd) < MAX_FD_SIZE) { \
        (set)->fds_bits[(fd) / LINUX_NFDBITS] |= (1UL << ((fd) % LINUX_NFDBITS)); \
    } \
} while (0)
#define LINUX_FD_CLR(fd, set) do { \
    if ((fd) >= 0 && (fd) < MAX_FD_SIZE) { \
        (set)->fds_bits[(fd) / LINUX_NFDBITS] &= ~(1UL << ((fd) % LINUX_NFDBITS)); \
    } \
} while (0)
#define LINUX_FD_ISSET(fd, set) ( \
    ((fd) >= 0 && (fd) < MAX_FD_SIZE) ? \
    ((set)->fds_bits[(fd) / LINUX_NFDBITS] & (1UL << ((fd) % LINUX_NFDBITS))) != 0 : \
    0 \
)

/* Linux numbers that differ from Winsock's. */
enum
{
    GUEST_AF_INET6 = 10,
    GUEST_SOCK_NONBLOCK = 0x800,
    GUEST_SOCK_CLOEXEC = 0x80000,
};

struct fd_map_entry g_fd_map[MAX_FD_SIZE];
int g_next_fake_fd = 20;

static CRITICAL_SECTION g_fd_cs;
typedef struct GuestAddrInfo GuestAddrInfo;
static int guest_getaddrinfo(const char *node, const char *service, const GuestAddrInfo *hints, GuestAddrInfo **result);
static void guest_freeaddrinfo(GuestAddrInfo *result);
static int guest_getifaddrs(void *result);
static void guest_freeifaddrs(void *addresses);


int allocate_fd(SOCKET real_socket, int is_socket) {
    EnterCriticalSection(&g_fd_cs);
    DeviceDescriptor *device = NULL;

    for (int fd = g_next_fake_fd; fd < MAX_FD_SIZE; fd++) {
        device = getDevice(fd);
        if (device) continue;

        if (!g_fd_map[fd].used) {
            g_fd_map[fd].used = 1;
            g_fd_map[fd].fake_fd = fd;
            g_fd_map[fd].real_socket = real_socket;
            g_fd_map[fd].is_socket = is_socket;
            LeaveCriticalSection(&g_fd_cs);
            return fd;
        }
    }
    LeaveCriticalSection(&g_fd_cs);
    return -1;
}

void release_fd(int fd) {
    EnterCriticalSection(&g_fd_cs);
    if (g_fd_map[fd].used) {
        if (g_fd_map[fd].is_socket) {
            closesocket(g_fd_map[fd].real_socket);
        }
        g_fd_map[fd].used = 0;
        g_fd_map[fd].real_socket = 0;
        g_fd_map[fd].fake_fd = 0;
        g_fd_map[fd].is_socket = 0;
    }

    LeaveCriticalSection(&g_fd_cs);
}


static SOCKET fd_to_socket(int fd)
{
    if (fd < 0 || fd >= MAX_FD_SIZE || !g_fd_map[fd].used || !g_fd_map[fd].is_socket) {
        return INVALID_SOCKET;
    }
    return (SOCKET)g_fd_map[fd].real_socket;
}

SOCKET guest_socket_handle(int fd)
{
    EnterCriticalSection(&g_fd_cs);
    SOCKET socket = fd_to_socket(fd);
    LeaveCriticalSection(&g_fd_cs);
    return socket;
}

int guest_socket_ioctl(SOCKET socket, unsigned long request, void *argument)
{
    if (!argument) {
        errno = EFAULT;
        return -1;
    }
    u_long value = request == GUEST_FIONBIO ? *(int *)argument != 0 : 0;
    long operation = request == GUEST_FIONBIO ? FIONBIO : FIONREAD;
    if (ioctlsocket(socket, operation, &value) == SOCKET_ERROR) {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }
    if (operation == FIONREAD)
        *(int *)argument = (int)value;
    return 0;
}

static void convert_linux_to_win_fd_set(const linux_fd_set *linux_set, fd_set *win_set)
{
    if (!linux_set || !win_set) return;

    FD_ZERO(win_set);

    for (int fd = 0; fd < MAX_FD_SIZE; fd++) {
        if (LINUX_FD_ISSET(fd, linux_set)) {
            SOCKET s = fd_to_socket(fd);
            if (s != INVALID_SOCKET) {
                FD_SET(s, win_set);
            }
        }
    }
}

static void convert_win_to_linux_fd_set(const fd_set *win_set, linux_fd_set *linux_set)
{
    if (!win_set || !linux_set) return;

    LINUX_FD_ZERO(linux_set);

    for (int fd = 0; fd < MAX_FD_SIZE; fd++) {
        SOCKET s = fd_to_socket(fd);
        if (s != INVALID_SOCKET && FD_ISSET(s, win_set)) {
            LINUX_FD_SET(fd, linux_set);
        }
    }
}

void networkBridge_initBridges(void)
{
    log_debug(plfNetwork, "Initializing Network Bridges...");
    InitializeCriticalSection(&g_fd_cs);
    for (int i = 0; i < MAX_FD_SIZE; i++) {
        g_fd_map[i].used = 0;
        g_fd_map[i].fake_fd = 0;
        g_fd_map[i].real_socket = 0;
        g_fd_map[i].is_socket = 0;
        g_fd_map[i].file_handle = INVALID_HANDLE_VALUE;
    }

    symbol_register("socket", hook_socket, NULL);
    symbol_register("connect", hook_connect, NULL);
    symbol_register("bind", hook_bind, NULL);
    symbol_register("listen", hook_listen, NULL);
    symbol_register("accept", hook_accept, NULL);
    symbol_register("send", hook_send, NULL);
    symbol_register("recv", hook_recv, NULL);
    symbol_register("sendto", hook_sendto, NULL);
    symbol_register("recvfrom", hook_recvfrom, NULL);
    symbol_register("shutdown", hook_shutdown, NULL);
    symbol_register("close", hook_net_close, NULL);
    symbol_register("setsockopt", hook_setsockopt, NULL);
    symbol_register("getsockopt", hook_getsockopt, NULL);
    symbol_register("inet_pton", hook_inet_pton, NULL);
    symbol_register("inet_aton", hook_inet_aton, NULL);
    symbol_register("inet_addr", hook_inet_addr, NULL);
    symbol_register("inet_ntoa", hook_inet_ntoa, NULL);
    symbol_register("ntohs", hook_ntohs, NULL);
    symbol_register("htons", hook_htons, NULL);
    symbol_register("htonl", hook_htonl, NULL);
    symbol_register("ntohl", hook_ntohl, NULL);
    symbol_register("gethostbyname_r", hook_Gethostbyname_r, NULL);
    symbol_register("gethostbyaddr_r", hook_Gethostbyaddr_r, NULL);
    symbol_register("gethostbyname", hook_Gethostbyname, NULL);
    symbol_register("gethostbyaddr", hook_Gethostbyaddr, NULL);
    symbol_register("getaddrinfo", guest_getaddrinfo, NULL);
    symbol_register("freeaddrinfo", guest_freeaddrinfo, NULL);
    symbol_register("select", hook_select, NULL);

    symbol_register("getsockname", hook_getsockname, NULL);
    symbol_register("getpeername", hook_getpeername, NULL);
    symbol_register("sendmsg", hook_sendmsg, NULL);
    symbol_register("recvmsg", hook_recvmsg, NULL);
    symbol_register("inet_ntop", hook_inet_ntop, NULL);
    symbol_register("getservbyname", hook_getservbyname, NULL);
    symbol_register("if_nametoindex", if_nametoindex, NULL);
    symbol_register("if_indextoname", if_indextoname, NULL);
    symbol_register("getifaddrs", guest_getifaddrs, NULL);
    symbol_register("freeifaddrs", guest_freeifaddrs, NULL);
}

/* Linux i386 places ai_addr before ai_canonname. */
struct GuestAddrInfo {
    int flags, family, type, protocol;
    uint32_t addressLength;
    struct sockaddr *address;
    char *canonicalName;
    GuestAddrInfo *next;
};

static void guest_freeaddrinfo(GuestAddrInfo *result)
{
    while (result) {
        GuestAddrInfo *next = result->next;
        free(result);
        result = next;
    }
}

static int guest_getaddrinfo(const char *node, const char *service, const GuestAddrInfo *hints, GuestAddrInfo **result)
{
    enum {
        LINUX_EAI_BADFLAGS = -1, LINUX_EAI_NONAME = -2, LINUX_EAI_AGAIN = -3, LINUX_EAI_FAIL = -4,
        LINUX_EAI_FAMILY = -6, LINUX_EAI_SOCKTYPE = -7, LINUX_EAI_SERVICE = -8, LINUX_EAI_MEMORY = -10,
    };
    if (!result)
        return LINUX_EAI_FAIL;
    *result = NULL;

    /* The guest socket bridge supports AF_INET. Keep AF_UNSPEC queries on IPv4. */
    struct addrinfo nativeHints = {.ai_family = AF_INET};
    if (hints) {
        if (hints->family != AF_UNSPEC && hints->family != AF_INET)
            return LINUX_EAI_FAMILY;
        static const struct { int linuxFlag, nativeFlag; } flags[] = {
            {0x0001, AI_PASSIVE}, {0x0002, AI_CANONNAME}, {0x0004, AI_NUMERICHOST},
            {0x0020, AI_ADDRCONFIG}, {0x0400, AI_NUMERICSERV},
        };
        /* V4MAPPED and ALL only affect IPv6 results. */
        int remainingFlags = hints->flags & ~(0x0008 | 0x0010);
        for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
            if (remainingFlags & flags[i].linuxFlag) {
                nativeHints.ai_flags |= flags[i].nativeFlag;
                remainingFlags &= ~flags[i].linuxFlag;
            }
        }
        if (remainingFlags)
            return LINUX_EAI_BADFLAGS;
        nativeHints.ai_socktype = hints->type;
        nativeHints.ai_protocol = hints->protocol;
    }

    struct addrinfo *native = NULL;
    switch (getaddrinfo(dns_hook_resolve(node, false), service, &nativeHints, &native)) {
    case 0: break;
    case EAI_AGAIN: return LINUX_EAI_AGAIN;
    case EAI_BADFLAGS: return LINUX_EAI_BADFLAGS;
    case EAI_FAMILY: return LINUX_EAI_FAMILY;
    case EAI_MEMORY: return LINUX_EAI_MEMORY;
    case EAI_NONAME: return LINUX_EAI_NONAME;
    case EAI_SERVICE: return LINUX_EAI_SERVICE;
    case EAI_SOCKTYPE: return LINUX_EAI_SOCKTYPE;
    default: return LINUX_EAI_FAIL;
    }

    GuestAddrInfo **tail = result;
    for (const struct addrinfo *entry = native; entry; entry = entry->ai_next) {
        size_t nameLength = entry->ai_canonname ? strlen(entry->ai_canonname) + 1 : 0;
        GuestAddrInfo *guest = calloc(1, sizeof(*guest) + entry->ai_addrlen + nameLength);
        if (!guest) {
            freeaddrinfo(native);
            guest_freeaddrinfo(*result);
            *result = NULL;
            return LINUX_EAI_MEMORY;
        }
        guest->flags = hints ? hints->flags : 0;
        guest->family = entry->ai_family;
        guest->type = entry->ai_socktype;
        guest->protocol = entry->ai_protocol;
        guest->addressLength = (uint32_t)entry->ai_addrlen;
        guest->address = (struct sockaddr *)(guest + 1);
        memcpy(guest->address, entry->ai_addr, entry->ai_addrlen);
        if (nameLength) {
            guest->canonicalName = (char *)guest->address + entry->ai_addrlen;
            memcpy(guest->canonicalName, entry->ai_canonname, nameLength);
        }
        *tail = guest;
        tail = &guest->next;
    }
    freeaddrinfo(native);
    return 0;
}

typedef struct GuestIfAddress
{
    struct GuestIfAddress *next;
    char *name;
    unsigned flags;
    struct sockaddr *address;
    struct sockaddr *netmask;
    struct sockaddr *broadcast;
    void *data;
    char interfaceName[16];
    struct sockaddr_in ip, mask, broadcastAddress;
} GuestIfAddress;

static void guest_freeifaddrs(void *addresses)
{
    GuestIfAddress *entry = addresses;
    while (entry)
    {
        GuestIfAddress *next = entry->next;
        free(entry);
        entry = next;
    }
}

static int guest_getifaddrs(void *result)
{
    GuestIfAddress **addresses = result;
    if (!addresses)
    {
        errno = EINVAL;
        return -1;
    }
    *addresses = NULL;

    ULONG size = 15000;
    IP_ADAPTER_ADDRESSES *adapters = NULL;
    DWORD error;
    do
    {
        free(adapters);
        adapters = malloc(size);
        if (!adapters)
        {
            errno = ENOMEM;
            return -1;
        }
        error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                    GAA_FLAG_SKIP_DNS_SERVER, NULL, adapters, &size);
    } while (error == ERROR_BUFFER_OVERFLOW);

    if (error != NO_ERROR)
    {
        free(adapters);
        if (error == ERROR_NO_DATA)
            return 0;
        errno = EIO;
        return -1;
    }

    GuestIfAddress **tail = addresses;
    for (const IP_ADAPTER_ADDRESSES *adapter = adapters; adapter; adapter = adapter->Next)
    {
        bool loopback = adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
        for (const IP_ADAPTER_UNICAST_ADDRESS *ip = adapter->FirstUnicastAddress; ip; ip = ip->Next)
        {
            if (!ip->Address.lpSockaddr || ip->Address.lpSockaddr->sa_family != AF_INET ||
                ip->OnLinkPrefixLength > 32)
                continue;
            GuestIfAddress *entry = calloc(1, sizeof(*entry));
            if (!entry)
            {
                free(adapters);
                guest_freeifaddrs(*addresses);
                *addresses = NULL;
                errno = ENOMEM;
                return -1;
            }
            if (loopback)
                strcpy(entry->interfaceName, "lo");
            else
                snprintf(entry->interfaceName, sizeof(entry->interfaceName), "eth%lu", (unsigned long)adapter->IfIndex);
            entry->name = entry->interfaceName;
            entry->flags = (adapter->OperStatus == IfOperStatusUp ? 0x41 : 0) | (loopback ? 0x08 : 0x02);
            entry->ip = *(const struct sockaddr_in *)ip->Address.lpSockaddr;
            entry->mask.sin_family = AF_INET;
            entry->mask.sin_addr.s_addr = htonl(ip->OnLinkPrefixLength == 0 ? 0 :
                UINT32_MAX << (32 - ip->OnLinkPrefixLength));
            entry->address = (struct sockaddr *)&entry->ip;
            entry->netmask = (struct sockaddr *)&entry->mask;
            if (!loopback)
            {
                entry->broadcastAddress.sin_family = AF_INET;
                entry->broadcastAddress.sin_addr.s_addr = entry->ip.sin_addr.s_addr | ~entry->mask.sin_addr.s_addr;
                entry->broadcast = (struct sockaddr *)&entry->broadcastAddress;
            }
            *tail = entry;
            tail = &entry->next;
        }
    }
    free(adapters);
    return 0;
}

int guest_network_hardware_address(void *request)
{
    char *name = request;
    if (!name || !memchr(name, '\0', 16))
    {
        errno = EINVAL;
        return -1;
    }
    char *end = NULL;
    unsigned long index = strncmp(name, "eth", 3) == 0 ? strtoul(name + 3, &end, 10) : 0;
    MIB_IF_ROW2 row = {.InterfaceIndex = index};
    if (!index || !end || *end || GetIfEntry2(&row) != NO_ERROR || row.PhysicalAddressLength != 6)
    {
        errno = 19; /* Linux ENODEV */
        return -1;
    }
    struct sockaddr *address = (void *)(name + 16);
    memset(address, 0, sizeof(*address));
    address->sa_family = 1; /* ARPHRD_ETHER */
    memcpy(address->sa_data, row.PhysicalAddress, row.PhysicalAddressLength);
    return 0;
}

int hook_getsockname(int fd, struct sockaddr *addr, int *addrlen)
{
    int ret = getsockname(fd_to_socket(fd), addr, addrlen);
    if (ret == SOCKET_ERROR)
        errno = linux_errno_from_winsock(WSAGetLastError());
    return ret;
}

int hook_getpeername(int fd, struct sockaddr *addr, int *addrlen)
{
    int ret = getpeername(fd_to_socket(fd), addr, addrlen);
    if (ret == SOCKET_ERROR)
        errno = linux_errno_from_winsock(WSAGetLastError());
    return ret;
}

struct linux_iovec
{
    void *iov_base;
    size_t iov_len;
};

struct linux_msghdr
{
    void *msg_name;
    uint32_t msg_namelen;
    struct linux_iovec *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
};

int hook_sendmsg(int fd, const struct linux_msghdr *msg, int flags)
{
    size_t total = 0;
    for (size_t i = 0; i < msg->msg_iovlen; ++i)
        total += msg->msg_iov[i].iov_len;

    char *buffer = (char *)malloc(total ? total : 1);
    if (!buffer)
    {
        errno = ENOMEM;
        return -1;
    }
    size_t offset = 0;
    for (size_t i = 0; i < msg->msg_iovlen; ++i)
    {
        memcpy(buffer + offset, msg->msg_iov[i].iov_base, msg->msg_iov[i].iov_len);
        offset += msg->msg_iov[i].iov_len;
    }

    int ret = msg->msg_name
                  ? hook_sendto(fd, buffer, (int)total, flags, (const struct sockaddr *)msg->msg_name, (int)msg->msg_namelen)
                  : hook_send(fd, buffer, (int)total, flags);
    free(buffer);
    return ret;
}

int hook_recvmsg(int fd, struct linux_msghdr *msg, int flags)
{
    size_t total = 0;
    for (size_t i = 0; i < msg->msg_iovlen; ++i)
        total += msg->msg_iov[i].iov_len;

    char *buffer = (char *)malloc(total ? total : 1);
    if (!buffer)
    {
        errno = ENOMEM;
        return -1;
    }

    int nameLen = (int)msg->msg_namelen;
    int ret = msg->msg_name
                  ? hook_recvfrom(fd, buffer, (int)total, flags, (struct sockaddr *)msg->msg_name, &nameLen)
                  : hook_recv(fd, buffer, (int)total, flags);
    if (ret > 0)
    {
        size_t left = (size_t)ret, offset = 0;
        for (size_t i = 0; i < msg->msg_iovlen && left; ++i)
        {
            size_t chunk = msg->msg_iov[i].iov_len < left ? msg->msg_iov[i].iov_len : left;
            memcpy(msg->msg_iov[i].iov_base, buffer + offset, chunk);
            offset += chunk;
            left -= chunk;
        }
        if (msg->msg_name)
            msg->msg_namelen = (uint32_t)nameLen;
    }
    msg->msg_controllen = 0;
    msg->msg_flags = 0;
    free(buffer);
    return ret;
}

const char *hook_inet_ntop(int af, const void *src, char *dst, uint32_t size)
{
    /* Linux AF_INET6 is 10, Winsock's 23. */
    if (af == GUEST_AF_INET6)
        af = AF_INET6;
    return inet_ntop(af, src, dst, size);
}

/* glibc's servent has an int s_port. */
struct linux_servent
{
    char *s_name;
    char **s_aliases;
    int s_port;
    char *s_proto;
};

struct linux_servent *hook_getservbyname(const char *name, const char *proto)
{
    static struct linux_servent result;
    struct servent *ent = getservbyname(name, proto);
    if (!ent)
        return NULL;
    result.s_name = ent->s_name;
    result.s_aliases = ent->s_aliases;
    result.s_port = (unsigned short)ent->s_port;
    result.s_proto = ent->s_proto;
    return &result;
}

unsigned long hook_inet_addr(const char *cp)
{
    return inet_addr(cp);
}

int hook_inet_aton(const char *cp, struct in_addr *inp)
{
    unsigned long addr = hook_inet_addr(cp);
    if (addr == INADDR_NONE && strcmp(cp, "255.255.255.255") != 0)
        return 0;
    if (inp)
        inp->s_addr = addr;
    return 1;
}

int hook_inet_pton(int af, const char *src, void *dst)
{
    if (af == GUEST_AF_INET6)
        af = AF_INET6;
    else if (af != AF_INET)
    {
        errno = LINUX_EAFNOSUPPORT;
        return -1;
    }
    return InetPtonA(af, src, dst) == 1 ? 1 : 0;
}

char *hook_inet_ntoa(struct in_addr in)
{
    return inet_ntoa(in);
}
uint16_t hook_ntohs(uint16_t netshort)
{
    return ntohs(netshort);
}
uint16_t hook_htons(uint16_t hostshort)
{
    return htons(hostshort);
}
uint32_t hook_ntohl(uint32_t netlong)
{
    return ntohl(netlong);
}
uint32_t hook_htonl(uint32_t hostlong)
{
    return htonl(hostlong);
}

int hook_socket(int af, int type, int protocol)
{
    if (af == GUEST_AF_INET6)
        af = AF_INET6;
    /* Linux takes these two flags in the type. Windows runs no exec, so
       close-on-exec has nothing to do. */
    bool nonblocking = (type & GUEST_SOCK_NONBLOCK) != 0;
    type &= ~(GUEST_SOCK_NONBLOCK | GUEST_SOCK_CLOEXEC);

    SOCKET s = INVALID_SOCKET;
    if (g_netFunc.socket)
        s = g_netFunc.socket(af, type, protocol);
    else
        s = socket(af, type, protocol);

    if (s == INVALID_SOCKET)
    {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }
    u_long enable = 1;
    if (nonblocking && ioctlsocket(s, FIONBIO, &enable) == SOCKET_ERROR)
    {
        errno = linux_errno_from_winsock(WSAGetLastError());
        closesocket(s);
        return -1;
    }
    int fd = allocate_fd(s, 1);
    if (fd < 0)
    {
        closesocket(s);
        errno = LINUX_EMFILE;
    }
    return fd;
}

int hook_connect(int fd, const struct sockaddr *name, int namelen)
{
    SOCKET s = fd_to_socket(fd);

    /* On Linux a connect to 0.0.0.0 reaches this machine; Winsock refuses it (WSAEADDRNOTAVAIL).
     * The WMMT4 terminal sends its own requests to its relay this way (0.0.0.0:50765). */
    struct sockaddr_in local;
    if (name && namelen >= (int)sizeof(local) && name->sa_family == AF_INET &&
        ((const struct sockaddr_in *)name)->sin_addr.s_addr == htonl(INADDR_ANY)) {
        memcpy(&local, name, sizeof(local));
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        name = (const struct sockaddr *)&local;
        namelen = sizeof(local);
    }

    int ret = 0;
    if(g_netFunc.connect)
        ret = g_netFunc.connect(s, name, namelen);

    else
        ret = connect(s, name, namelen);

    if (ret == SOCKET_ERROR)
    {
        int error = WSAGetLastError();
        /* A nonblocking connect that has started is EINPROGRESS on Linux. */
        errno = error == WSAEWOULDBLOCK ? LINUX_EINPROGRESS : linux_errno_from_winsock(error);
        return -1;
    }
    return 0;
}

int hook_bind(int fd, const struct sockaddr *name, int namelen)
{
    SOCKET s = fd_to_socket(fd);
    int ret = 0;
    if(g_netFunc.bind)
        ret = g_netFunc.bind(s, name, namelen);
    else
        ret = bind(s, name, namelen);

    if (ret == SOCKET_ERROR)
    {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }

    return 0;
}

int hook_listen(int fd, int backlog)
{
    SOCKET s = fd_to_socket(fd);
    int ret = 0;
    if(g_netFunc.listen)
        ret = g_netFunc.listen(s, backlog);
    else
        ret = listen(s, backlog);

    if (ret == SOCKET_ERROR)
    {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }

    return (int)ret;
}

int hook_accept(int fd, struct sockaddr *addr, int *addrlen)
{
    SOCKET s = fd_to_socket(fd);
    SOCKET accepted = g_netFunc.accept ? (SOCKET)g_netFunc.accept(s, addr, addrlen) : accept(s, addr, addrlen);
    if (accepted == INVALID_SOCKET)
    {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }

    /* On Linux the new socket starts blocking. Winsock copies the listener's mode. */
    u_long blocking = 0;
    ioctlsocket(accepted, FIONBIO, &blocking);

    /* The guest gets a descriptor of its own table, like the one of socket(). */
    int acceptedFd = allocate_fd(accepted, 1);
    if (acceptedFd < 0)
    {
        closesocket(accepted);
        errno = LINUX_EMFILE;
    }
    return acceptedFd;
}

int hook_recv(int fd, char *buf, int len, int flags)
{
    SOCKET s = fd_to_socket(fd);
    if (flags & 0x40) {
        flags &= ~0x40;
    }

    int ret = 0;
    if(g_netFunc.recv)
        ret = g_netFunc.recv(s, buf, len, flags);
    else
        ret = recv(s, buf, len, flags);

    if (ret == SOCKET_ERROR)
    {
        int error = WSAGetLastError();
        if (error == WSAEWOULDBLOCK)
            linux_events_socket_drained(fd);
        errno = linux_errno_from_winsock(error);
    }
    return ret;
}

/* Linux reports sending after shutdown(SHUT_WR) as EPIPE. */
static int send_errno(int wsaError)
{
    return wsaError == WSAESHUTDOWN ? LINUX_EPIPE : linux_errno_from_winsock(wsaError);
}

int hook_send(int fd, const char *buf, int len, int flags)
{
    SOCKET s = fd_to_socket(fd);

    flags &= ~(0x4000 | 0x40);

    int ret = 0;
    if(g_netFunc.send)
        ret = g_netFunc.send(s, buf, len, flags);
    else
        ret = send(s, buf, len, flags);

    if (ret == SOCKET_ERROR)
    {
        errno = send_errno(WSAGetLastError());
        return -1;
    }
    return (int)ret;
}

int hook_recvfrom(int fd, char *buf, int len, int flags, struct sockaddr *from, int *fromlen)
{
    SOCKET s = fd_to_socket(fd);
    if (flags & 0x40) flags &= ~0x40;
    int ret = 0;
    if(g_netFunc.recvfrom)
        ret = g_netFunc.recvfrom(s, buf, len, flags, from, fromlen);
    else
        ret = recvfrom(s, buf, len, flags, from, fromlen);

    if (ret == SOCKET_ERROR)
    {
        int error = WSAGetLastError();
        if (error == WSAEWOULDBLOCK)
            linux_events_socket_drained(fd);
        else
            log_debug(plfNetwork, "recvfrom failed: fd=%d, Winsock error=%d", fd, error);
        errno = linux_errno_from_winsock(error);
    }
    return ret;
}

int hook_sendto(int fd, const char *buf, int len, int flags, const struct sockaddr *to, int tolen)
{
    SOCKET s = fd_to_socket(fd);
    flags &= ~(0x4000 | 0x40);
    int ttl = 64;
    setsockopt(s, IPPROTO_IP, IP_TTL, (const char*)&ttl, sizeof(ttl));
    int ret = 0;
    if(g_netFunc.sendto)
        ret = g_netFunc.sendto(s, buf, len, flags, to, tolen);
    else
        ret = sendto(s, buf, len, flags, to, tolen);

    if (ret == SOCKET_ERROR)
    {
        errno = send_errno(WSAGetLastError());
    }
    return ret;
}

/*
 * Socket options. The guest passes Linux level and option numbers and Linux
 * value layouts; each supported option is listed with its Winsock number and
 * the way its value is converted. An option that is not listed fails with
 * ENOPROTOOPT, as Linux does for an option it does not know.
 */
typedef enum
{
    VALUE_INT,             /* int on both sides */
    VALUE_BYTE_OR_INT,     /* Linux takes a u_char or an int, Winsock a DWORD */
    VALUE_LINGER,          /* struct linger: two ints on Linux, two u_shorts on Winsock */
    VALUE_TIMEVAL,         /* struct timeval on Linux, milliseconds on Winsock */
    VALUE_ERROR,           /* pending error: a Winsock code, returned as a Linux errno */
    VALUE_MEMBERSHIP,      /* struct ip_mreq or ip_mreqn */
    VALUE_INTERFACE,       /* struct in_addr, ip_mreq or ip_mreqn naming an interface */
    VALUE_NOT_SUPPORTED,   /* accepted without effect, see the table */
} OptionValue;

typedef struct
{
    int guestLevel;
    int guestName;
    int level;
    int name;
    OptionValue value;
} SocketOption;

enum
{
    GUEST_IPPROTO_IP = 0,
    GUEST_SOL_SOCKET = 1,
    GUEST_IPPROTO_TCP = 6,
};

static const SocketOption socketOptions[] = {
    {GUEST_SOL_SOCKET, 1, SOL_SOCKET, SO_DEBUG, VALUE_INT},
    {GUEST_SOL_SOCKET, 2, SOL_SOCKET, SO_REUSEADDR, VALUE_INT},
    {GUEST_SOL_SOCKET, 3, SOL_SOCKET, SO_TYPE, VALUE_INT},
    {GUEST_SOL_SOCKET, 4, SOL_SOCKET, SO_ERROR, VALUE_ERROR},
    {GUEST_SOL_SOCKET, 5, SOL_SOCKET, SO_DONTROUTE, VALUE_INT},
    {GUEST_SOL_SOCKET, 6, SOL_SOCKET, SO_BROADCAST, VALUE_INT},
    {GUEST_SOL_SOCKET, 7, SOL_SOCKET, SO_SNDBUF, VALUE_INT},
    {GUEST_SOL_SOCKET, 8, SOL_SOCKET, SO_RCVBUF, VALUE_INT},
    {GUEST_SOL_SOCKET, 9, SOL_SOCKET, SO_KEEPALIVE, VALUE_INT},
    {GUEST_SOL_SOCKET, 10, SOL_SOCKET, SO_OOBINLINE, VALUE_INT},
    {GUEST_SOL_SOCKET, 13, SOL_SOCKET, SO_LINGER, VALUE_LINGER},
    {GUEST_SOL_SOCKET, 18, SOL_SOCKET, SO_RCVLOWAT, VALUE_INT},
    {GUEST_SOL_SOCKET, 19, SOL_SOCKET, SO_SNDLOWAT, VALUE_INT},
    {GUEST_SOL_SOCKET, 20, SOL_SOCKET, SO_RCVTIMEO, VALUE_TIMEVAL},
    {GUEST_SOL_SOCKET, 21, SOL_SOCKET, SO_SNDTIMEO, VALUE_TIMEVAL},
    /* SO_TIMESTAMP: recvmsg here returns no control messages, so the guest
       never receives the timestamps it asks for. */
    {GUEST_SOL_SOCKET, 29, 0, 0, VALUE_NOT_SUPPORTED},
    {GUEST_SOL_SOCKET, 30, SOL_SOCKET, SO_ACCEPTCONN, VALUE_INT},
    /* The FORCE forms let root pass the system-wide buffer limit; the games
       run as root and Winsock has no such limit. */
    {GUEST_SOL_SOCKET, 32, SOL_SOCKET, SO_SNDBUF, VALUE_INT},
    {GUEST_SOL_SOCKET, 33, SOL_SOCKET, SO_RCVBUF, VALUE_INT},

    {GUEST_IPPROTO_IP, 1, IPPROTO_IP, IP_TOS, VALUE_INT},
    {GUEST_IPPROTO_IP, 2, IPPROTO_IP, IP_TTL, VALUE_INT},
    {GUEST_IPPROTO_IP, 32, IPPROTO_IP, IP_MULTICAST_IF, VALUE_INTERFACE},
    {GUEST_IPPROTO_IP, 33, IPPROTO_IP, IP_MULTICAST_TTL, VALUE_BYTE_OR_INT},
    {GUEST_IPPROTO_IP, 34, IPPROTO_IP, IP_MULTICAST_LOOP, VALUE_BYTE_OR_INT},
    {GUEST_IPPROTO_IP, 35, IPPROTO_IP, IP_ADD_MEMBERSHIP, VALUE_MEMBERSHIP},
    {GUEST_IPPROTO_IP, 36, IPPROTO_IP, IP_DROP_MEMBERSHIP, VALUE_MEMBERSHIP},

    {GUEST_IPPROTO_TCP, 1, IPPROTO_TCP, TCP_NODELAY, VALUE_INT},
    {GUEST_IPPROTO_TCP, 2, IPPROTO_TCP, TCP_MAXSEG, VALUE_INT},
    {GUEST_IPPROTO_TCP, 4, IPPROTO_TCP, TCP_KEEPIDLE, VALUE_INT},
    {GUEST_IPPROTO_TCP, 5, IPPROTO_TCP, TCP_KEEPINTVL, VALUE_INT},
    {GUEST_IPPROTO_TCP, 6, IPPROTO_TCP, TCP_KEEPCNT, VALUE_INT},
};

typedef struct
{
    int onoff;
    int seconds;
} GuestLinger;

typedef struct
{
    int32_t seconds;
    int32_t microseconds;
} GuestTimeval;

/* struct ip_mreqn; struct ip_mreq is its first two fields. */
typedef struct
{
    struct in_addr group;
    struct in_addr address;
    int interfaceIndex;
} GuestMulticastRequest;

static const SocketOption *find_socket_option(int level, int name)
{
    for (size_t i = 0; i < sizeof(socketOptions) / sizeof(socketOptions[0]); ++i)
    {
        if (socketOptions[i].guestLevel == level && socketOptions[i].guestName == name)
            return &socketOptions[i];
    }
    return NULL;
}

static int socket_option_error(int error)
{
    errno = error;
    return -1;
}

/* Winsock takes an interface as its address, or as 0.0.0.<index>. */
static struct in_addr interface_from_request(const GuestMulticastRequest *request, int length)
{
    struct in_addr address = request->address;
    if (length >= (int)sizeof(GuestMulticastRequest) && address.s_addr == 0)
        address.s_addr = htonl((u_long)request->interfaceIndex);
    return address;
}

static int native_setsockopt(SOCKET socket, int level, int name, const void *value, int length)
{
    int result = g_netFunc.setsockopt ?
        g_netFunc.setsockopt(socket, level, name, value, length) :
        setsockopt(socket, level, name, value, length);
    if (result == SOCKET_ERROR)
        return socket_option_error(linux_errno_from_winsock(WSAGetLastError()));
    return 0;
}

static int native_getsockopt(SOCKET socket, int level, int name, void *value, int *length)
{
    int result = g_netFunc.getsockopt ?
        g_netFunc.getsockopt(socket, level, name, value, length) :
        getsockopt(socket, level, name, value, length);
    if (result == SOCKET_ERROR)
        return socket_option_error(linux_errno_from_winsock(WSAGetLastError()));
    return 0;
}

int hook_setsockopt(int fd, int level, int optname, const char *optval, int optlen)
{
    const SocketOption *option = find_socket_option(level, optname);
    if (!option)
        return socket_option_error(LINUX_ENOPROTOOPT);
    if (option->value == VALUE_NOT_SUPPORTED)
        return 0;
    if (option->value == VALUE_ERROR)
        return socket_option_error(LINUX_ENOPROTOOPT); /* SO_ERROR is read-only */
    if (!optval)
        return socket_option_error(LINUX_EFAULT);

    SOCKET socket = fd_to_socket(fd);
    switch (option->value)
    {
    case VALUE_INT:
        if (optlen < (int)sizeof(int))
            return socket_option_error(LINUX_EINVAL);
        return native_setsockopt(socket, option->level, option->name, optval, sizeof(int));

    case VALUE_BYTE_OR_INT:
    {
        if (optlen < 1)
            return socket_option_error(LINUX_EINVAL);
        DWORD value = optlen >= (int)sizeof(int) ? (DWORD)*(const int *)optval : *(const unsigned char *)optval;
        return native_setsockopt(socket, option->level, option->name, &value, sizeof(value));
    }

    case VALUE_LINGER:
    {
        if (optlen < (int)sizeof(GuestLinger))
            return socket_option_error(LINUX_EINVAL);
        const GuestLinger *guest = (const GuestLinger *)optval;
        struct linger value = {.l_onoff = guest->onoff != 0, .l_linger = (u_short)guest->seconds};
        return native_setsockopt(socket, option->level, option->name, &value, sizeof(value));
    }

    case VALUE_TIMEVAL:
    {
        if (optlen < (int)sizeof(GuestTimeval))
            return socket_option_error(LINUX_EINVAL);
        const GuestTimeval *guest = (const GuestTimeval *)optval;
        if (guest->seconds < 0 || guest->microseconds < 0 || guest->microseconds >= 1000000)
            return socket_option_error(LINUX_EINVAL);
        DWORD milliseconds = (DWORD)guest->seconds * 1000 + (DWORD)(guest->microseconds + 999) / 1000;
        return native_setsockopt(socket, option->level, option->name, &milliseconds, sizeof(milliseconds));
    }

    case VALUE_MEMBERSHIP:
    {
        if (optlen < (int)sizeof(struct ip_mreq))
            return socket_option_error(LINUX_EINVAL);
        const GuestMulticastRequest *guest = (const GuestMulticastRequest *)optval;
        struct ip_mreq value = {.imr_multiaddr = guest->group, .imr_interface = interface_from_request(guest, optlen)};
        return native_setsockopt(socket, option->level, option->name, &value, sizeof(value));
    }

    case VALUE_INTERFACE:
    {
        if (optlen < (int)sizeof(struct in_addr))
            return socket_option_error(LINUX_EINVAL);
        struct in_addr value = *(const struct in_addr *)optval;
        if (optlen >= (int)sizeof(struct ip_mreq))
            value = interface_from_request((const GuestMulticastRequest *)optval, optlen);
        return native_setsockopt(socket, option->level, option->name, &value, sizeof(value));
    }

    default:
        return socket_option_error(LINUX_ENOPROTOOPT);
    }
}

/* Copies a value out the way Linux does: at most *optlen bytes, and *optlen
   becomes the length written. */
static int return_option(const void *value, int size, char *optval, int *optlen)
{
    if (!optval || !optlen)
        return socket_option_error(LINUX_EFAULT);
    if (*optlen < 0)
        return socket_option_error(LINUX_EINVAL);
    int length = *optlen < size ? *optlen : size;
    memcpy(optval, value, (size_t)length);
    *optlen = length;
    return 0;
}

int hook_getsockopt(int fd, int level, int optname, char *optval, int *optlen)
{
    const SocketOption *option = find_socket_option(level, optname);
    if (!option || option->value == VALUE_NOT_SUPPORTED)
        return socket_option_error(LINUX_ENOPROTOOPT);

    SOCKET socket = fd_to_socket(fd);
    switch (option->value)
    {
    case VALUE_INT:
    case VALUE_ERROR:
    {
        int value = 0;
        int length = sizeof(value);
        if (native_getsockopt(socket, option->level, option->name, &value, &length) < 0)
            return -1;
        if (option->value == VALUE_ERROR && value != 0)
            value = linux_errno_from_winsock(value);
        return return_option(&value, sizeof(value), optval, optlen);
    }

    case VALUE_BYTE_OR_INT:
    {
        DWORD value = 0;
        int length = sizeof(value);
        if (native_getsockopt(socket, option->level, option->name, &value, &length) < 0)
            return -1;
        if (optlen && *optlen >= 1 && *optlen < (int)sizeof(int))
        {
            unsigned char byte = (unsigned char)value;
            return return_option(&byte, sizeof(byte), optval, optlen);
        }
        int guest = (int)value;
        return return_option(&guest, sizeof(guest), optval, optlen);
    }

    case VALUE_LINGER:
    {
        struct linger value = {0};
        int length = sizeof(value);
        if (native_getsockopt(socket, option->level, option->name, &value, &length) < 0)
            return -1;
        GuestLinger guest = {.onoff = value.l_onoff != 0, .seconds = value.l_linger};
        return return_option(&guest, sizeof(guest), optval, optlen);
    }

    case VALUE_TIMEVAL:
    {
        DWORD milliseconds = 0;
        int length = sizeof(milliseconds);
        if (native_getsockopt(socket, option->level, option->name, &milliseconds, &length) < 0)
            return -1;
        GuestTimeval guest = {.seconds = (int32_t)(milliseconds / 1000),
                              .microseconds = (int32_t)(milliseconds % 1000) * 1000};
        return return_option(&guest, sizeof(guest), optval, optlen);
    }

    case VALUE_INTERFACE:
    {
        struct in_addr value = {0};
        int length = sizeof(value);
        if (native_getsockopt(socket, option->level, option->name, &value, &length) < 0)
            return -1;
        return return_option(&value, sizeof(value), optval, optlen);
    }

    default:
        /* Linux cannot read the membership options either. */
        return socket_option_error(LINUX_ENOPROTOOPT);
    }
}

int hook_net_close(int fd)
{
    if (guest_socket_handle(fd) == INVALID_SOCKET)
        return hook_close(fd);

    linux_events_socket_closed(fd);
    release_fd(fd);
    return 0;
}

static int wait_select_timeout(struct timeval *timeout)
{
    if (!timeout) {
        Sleep(INFINITE);
        return 0;
    }
    if (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1000000) {
        errno = EINVAL;
        return -1;
    }
    uint64_t milliseconds = (uint64_t)timeout->tv_sec * 1000 + (timeout->tv_usec + 999) / 1000;
    while (milliseconds >= INFINITE) {
        Sleep(INFINITE - 1);
        milliseconds -= INFINITE - 1;
    }
    if (milliseconds)
        Sleep((DWORD)milliseconds);
    timeout->tv_sec = 0;
    timeout->tv_usec = 0;
    return 0;
}

/* A device whose bytes come from another thread, such as a serial link, becomes readable
   during the wait. */
static int wait_until_device_readable(DeviceDescriptor *device, struct timeval *timeout)
{
    uint64_t milliseconds = UINT64_MAX;
    if (timeout) {
        if (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1000000) {
            errno = EINVAL;
            return -1;
        }
        milliseconds = (uint64_t)timeout->tv_sec * 1000 + (timeout->tv_usec + 999) / 1000;
    }
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const uint64_t elapsed = GetTickCount64() - start;
        const bool readable = device->readReady(device->fd);
        if (readable || elapsed >= milliseconds) {
            if (timeout) {
                const uint64_t rest = readable && elapsed < milliseconds ? milliseconds - elapsed : 0;
                timeout->tv_sec = (long)(rest / 1000);
                timeout->tv_usec = (long)(rest % 1000) * 1000;
            }
            return readable;
        }
        Sleep(1);
    }
}

int hook_select(int nfds, linux_fd_set *readfds, linux_fd_set *writefds, linux_fd_set *exceptfds, struct timeval *timeout)
{
    if (nfds < 0) {
        errno = EINVAL;
        return -1;
    }
    if (nfds == 0 || (!readfds && !writefds && !exceptfds))
        return wait_select_timeout(timeout);

    DeviceDescriptor *device = getDevice(nfds-1);
    if (device) {
        if (!device->readReady)
            return device->fd;

        const int fd = device->fd;
        const bool wantsRead = readfds && LINUX_FD_ISSET(fd, readfds);
        const bool writable = writefds && LINUX_FD_ISSET(fd, writefds);
        if (exceptfds)
            LINUX_FD_CLR(fd, exceptfds);
        int readable = wantsRead && device->readReady(fd);
        if (!readable && !writable) {
            readable = wantsRead ? wait_until_device_readable(device, timeout) : wait_select_timeout(timeout);
            if (readable < 0)
                return -1;
        }
        if (!readable && readfds)
            LINUX_FD_CLR(fd, readfds);
        return readable + writable;
    }

    fd_set win_readfds, win_writefds, win_exceptfds;
    fd_set *p_readfds = NULL, *p_writefds = NULL, *p_exceptfds = NULL;

    if (readfds) {
        convert_linux_to_win_fd_set(readfds, &win_readfds);
        p_readfds = &win_readfds;
    }

    if (writefds) {
        convert_linux_to_win_fd_set(writefds, &win_writefds);
        p_writefds = &win_writefds;
    }

    if (exceptfds) {
        convert_linux_to_win_fd_set(exceptfds, &win_exceptfds);
        p_exceptfds = &win_exceptfds;
    }


    int ret = 0;
    if(g_netFunc.select)
        ret = g_netFunc.select(0, p_readfds, p_writefds, p_exceptfds, timeout);
    else
        ret = select(0, p_readfds, p_writefds, p_exceptfds, timeout);

    if (ret == SOCKET_ERROR) {
        errno = linux_errno_from_winsock(WSAGetLastError());
        return -1;
    }

    if (readfds && p_readfds) {
        convert_win_to_linux_fd_set(p_readfds, readfds);
    }

    if (writefds && p_writefds) {
        convert_win_to_linux_fd_set(p_writefds, writefds);
    }

    if (exceptfds && p_exceptfds) {
        convert_win_to_linux_fd_set(p_exceptfds, exceptfds);
    }

    return ret;
}

int hook_shutdown(int fd, int how)
{
    SOCKET s = fd_to_socket(fd);
    int ret = 0;
    if(g_netFunc.shutdown)
        ret = g_netFunc.shutdown(s, how);
    else
        ret = shutdown(s, how);

    if (ret == SOCKET_ERROR) {
        errno = linux_errno_from_winsock(WSAGetLastError());
    }
    return ret;
}

struct linux_hostent *hook_Gethostbyname(const char *name)
{
    static struct linux_hostent res;
    ZeroMemory(&res, sizeof(res));
    struct hostent *ret = gethostbyname(dns_hook_resolve(name, true));

    if (ret)
    {
        res.h_name = ret->h_name;
        res.h_aliases = ret->h_aliases;
        res.h_addrtype = (int)ret->h_addrtype;
        res.h_length = (int)ret->h_length;
        res.h_addr_list = ret->h_addr_list;
    }

    return &res;
}

int hook_Gethostbyname_r(const char *name, struct linux_hostent *ret, char *buf, size_t buflen, struct linux_hostent **result, int *h_errnop)
{
    name = dns_hook_resolve(name, true);

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;

    int ret_err = getaddrinfo(name, NULL, &hints, &res);
    if (ret_err != 0) {
        log_error(plfNetwork, "getaddrinfo %s failed: %s", name ? name : "(null)", gai_strerror(ret_err));
        if (h_errnop) {
            switch (ret_err) {
                case EAI_NONAME:
                    *h_errnop = HOST_NOT_FOUND;
                    break;
                case EAI_AGAIN:
                    *h_errnop = TRY_AGAIN;
                    break;
                case EAI_FAIL:
                    *h_errnop = NO_RECOVERY;
                    break;
                default:
                    *h_errnop = NO_RECOVERY;
                    break;
            }
        }
        if (result) *result = NULL;
        return -1;
    }

    int addr_count = 0;
    struct addrinfo *rp;

    for (rp = res; rp != NULL; rp = rp->ai_next) {
        if (rp->ai_family == AF_INET) {
            addr_count++;
        }
    }

    char *buf_ptr = buf;

    memset(ret, 0, sizeof(struct linux_hostent));

    ret->h_name = buf_ptr;
    strcpy(ret->h_name, name);
    buf_ptr += strlen(ret->h_name) + 1;

    ret->h_aliases = (char **)buf_ptr;
    ret->h_aliases[0] = NULL;
    buf_ptr += sizeof(char *);

    ret->h_addrtype = AF_INET;
    ret->h_length = sizeof(struct in_addr);

    ret->h_addr_list = (char **)buf_ptr;
    buf_ptr += (addr_count + 1) * sizeof(char *);

    int idx = 0;
    struct in_addr *addr_storage = (struct in_addr *)buf_ptr;
    for (rp = res; rp != NULL && idx < addr_count; rp = rp->ai_next) {
        if (rp->ai_family == AF_INET) {
            struct sockaddr_in *sa = (struct sockaddr_in *)rp->ai_addr;
            memcpy(&addr_storage[idx], &sa->sin_addr, sizeof(struct in_addr));
            ret->h_addr_list[idx] = (char *)&addr_storage[idx];
            idx++;
        }
    }

    *result = ret;
    *h_errnop = 0;

    freeaddrinfo(res);
    return 0;
}

int hook_Gethostbyaddr_r(const void *addr, int len, int type, void *ret, char *buf, size_t buflen, void **result,
                          int *h_errnop)
{
    return 0;
}

struct linux_hostent *hook_Gethostbyaddr(const void *addr, int len, int type)
{
    static struct linux_hostent res;
    ZeroMemory(&res, sizeof(res));
    struct hostent *ret = gethostbyaddr((const char *)addr, len, type);

    if (ret)
    {
        res.h_name = ret->h_name;
        res.h_aliases = ret->h_aliases;
        res.h_addrtype = (int)ret->h_addrtype;
        res.h_length = (int)ret->h_length;
        res.h_addr_list = ret->h_addr_list;
    }

    return &res;
}
