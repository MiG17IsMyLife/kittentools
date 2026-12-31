#ifndef SEGAAPI_EMU_CLOCK_H
#define SEGAAPI_EMU_CLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Maps wall time to mixer time. The mixer renders in blocks, so a call made during one block
 * is given a time in the next: every call is late by the same amount, about one block.
 */
typedef struct
{
    double lead; /* frames from wall time to mixer time */
    bool running;
} EmuClock;

/* A block of `frames` was requested at `seconds` and the mixer has now rendered up to `end`. */
void emuClockBlock(EmuClock *clock, double seconds, uint64_t end, size_t frames);
uint64_t emuClockNow(const EmuClock *clock, double seconds);

#endif
