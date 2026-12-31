#ifndef SEGAAPI_XAUDIO2_REVERB_H
#define SEGAAPI_XAUDIO2_REVERB_H

#include "emu_voice.h"

/* Stands in for the board's reverb in EAX "Bathroom" with XAudio2's own effect. */
bool xaudio2ReverbCreate(void);
void xaudio2ReverbFree(void);
void xaudio2ReverbReset(void);
void xaudio2ReverbProcess(float *const buses[EMU_BUS_COUNT], size_t frames, float volume);

#endif
