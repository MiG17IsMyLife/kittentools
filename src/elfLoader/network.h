#pragma once

#include <stdint.h>
#include <stddef.h>
#include <winsock2.h>
#include <windows.h>

#define MAX_FD_SIZE 1024
#define LINUX_NFDBITS (8 * sizeof(unsigned long))
#define GUEST_FIONREAD 0x541b
#define GUEST_FIONBIO 0x5421

struct linux_hostent {
    char* h_name;
    char** h_aliases;
    int h_addrtype;
    int h_length;
    char** h_addr_list;
};

typedef struct {
    unsigned long fds_bits[MAX_FD_SIZE / LINUX_NFDBITS];
} linux_fd_set;

struct fd_map_entry {
    int used;
    int fake_fd;
    SOCKET real_socket;
    int is_socket;
    HANDLE file_handle;
};

void networkBridge_initBridges(void);
SOCKET guest_socket_handle(int fd);
int guest_network_hardware_address(void *request);
int guest_socket_ioctl(SOCKET socket, unsigned long request, void *argument);
/* recv and send on a guest socket descriptor, with Linux errno. */
int hook_recv(int fd, char *buf, int len, int flags);
int hook_send(int fd, const char *buf, int len, int flags);
