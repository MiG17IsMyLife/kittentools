#ifndef SEGAAPI_REVERB_H
#define SEGAAPI_REVERB_H

#include "emu_voice.h"

/* The reverb in FX slot 0. */
void segaapiReverbInit(void);
void segaapiReverbExit(void);
void segaapiReverbSetEnabled(bool enabled);
void segaapiReverbSetVolume(int millibels);
bool segaapiReverbSetEnvironment(unsigned int environment);
/* Adds the reverb of its bus to the speaker buses. */
void segaapiReverbProcess(float *const buses[EMU_BUS_COUNT], size_t frames);

#endif
