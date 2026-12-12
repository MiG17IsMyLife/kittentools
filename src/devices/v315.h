#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* V315 steering board used by the System N2 WMMT3 series. */
int v315_init(void);
ssize_t v315_read(int fd, void *buf, size_t count);
ssize_t v315_write(int fd, const void *buf, size_t count);
int v315_ioctl(int fd, unsigned long request, void *data);
int v315_close(int fd);

/* [2][3] centre (10-bit, low first), [4] spring, [6] viscosity, [8] reflect (signed) */
typedef void (*V315FrameSink)(const uint8_t frame[10]);
void v315_set_frame_sink(V315FrameSink sink);

typedef uint16_t (*V315PositionSource)(void);
void v315_set_position_source(V315PositionSource source);

void v315_set_instance(void *const *instance);

/* The self check is a ~1 frame pulse: answer it from the request call. */
void v315_report_motor_power(bool running);
void v315_report_self_check(void);
