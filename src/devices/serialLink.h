#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

struct linux_termios;

/* path: "COM3", or a named pipe ("\\.\pipe\name") another program has created. One line. */
void serialLinkConfigure(const char *path, const char *name);
/* Bytes the game writes before the far end is opened are sent once it is, and dropped only if
   opening it fails. Without this they are dropped. */
void serialLinkKeepBytesUntilConnected(void);

int serialLinkInit(void);
ssize_t serialLinkRead(int fd, void *buf, size_t count);
ssize_t serialLinkWrite(int fd, const void *buf, size_t count);
int serialLinkIoctl(int fd, unsigned long request, void *data);
int serialLinkSetAttr(int fd, const struct linux_termios *termios);
int serialLinkClose(int fd);
bool serialLinkReadReady(int fd);
