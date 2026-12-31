#include "emu_clock.h"

#include "emu_units.h"

#include <math.h>

/* Follows drift between the two clocks while ignoring jitter in the block requests. */
#define LEAD_DECAY 0.001
/* The output stopped for a while when the lead falls by more than this. */
#define LEAD_JUMP (EMU_SAMPLE_RATE / 10)

void emuClockBlock(EmuClock *clock, double seconds, uint64_t end, size_t frames)
{
    double lead = (double)end - seconds * EMU_SAMPLE_RATE;

    if (clock->running && lead < clock->lead && clock->lead - lead < LEAD_JUMP)
        lead = fmax(lead, clock->lead - LEAD_DECAY * (double)frames);
    clock->lead = lead;
    clock->running = true;
}

uint64_t emuClockNow(const EmuClock *clock, double seconds)
{
    double time = seconds * EMU_SAMPLE_RATE + clock->lead;

    return clock->running && time > 0.0 ? (uint64_t)time : 0;
}
