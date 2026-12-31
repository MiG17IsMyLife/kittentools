#ifndef SEGAAPI_CHORUS_H
#define SEGAAPI_CHORUS_H

#include "emu_chorus.h"

/* The chorus in FX slot 1. */
void segaapiChorusInit(void);
void segaapiChorusExit(void);
/* False if the driver file it needs is missing: slot 1 then stays silent. */
bool segaapiChorusAvailable(void);
void segaapiChorusSetEnabled(bool enabled);
void segaapiChorusSetVolume(int millibels);
bool segaapiChorusGetParams(EmuChorusParams *params);
bool segaapiChorusSetParams(const EmuChorusParams *params);
void segaapiChorusProcess(float *const buses[EMU_BUS_COUNT], size_t frames);

#endif
