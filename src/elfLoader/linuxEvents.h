#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

void linux_events_init(void);
bool linux_events_close(int fd, int *result);
bool linux_events_read(int fd, void *buffer, size_t size, ssize_t *result);
bool linux_events_write(int fd, const void *buffer, size_t size, ssize_t *result);
void linux_events_socket_drained(int fd);
void linux_events_socket_closed(int fd);
