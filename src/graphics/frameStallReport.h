#pragma once

/* What the game did during one frame, counted per kind of work. Used by
 * frameStall.c to say why a frame took too long; kept free of Windows so the
 * tests can build it. */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    STALL_FILE_OPEN,
    STALL_FILE_READ,
    STALL_SHADER,
    STALL_TEXTURE,
    STALL_SWAP,
    STALL_WAIT,
    STALL_KIND_COUNT
} StallKind;

#define STALL_NAME_MAX 96

typedef struct {
    unsigned count;
    uint64_t ticks;
    uint64_t bytes;
    uint64_t slowestTicks;
    char slowest[STALL_NAME_MAX]; /* name of the slowest call, if it had one */
} StallTally;

typedef struct {
    StallTally kinds[STALL_KIND_COUNT];
} StallBucket;

void stallBucket_add(StallBucket *bucket, StallKind kind, uint64_t ticks, uint64_t bytes, const char *name);

/* One line for the log. "presenter" is the thread that presents the frames,
 * "others" every other thread. The time the presenter spent outside the
 * counted work is shown as "other". Returns what snprintf returns. */
int frameStall_formatReport(char *out, size_t size, uint64_t intervalTicks, uint64_t ticksPerSecond,
                            const StallBucket *presenter, const StallBucket *others);
