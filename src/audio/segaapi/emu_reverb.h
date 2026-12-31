#ifndef SEGAAPI_EMU_REVERB_H
#define SEGAAPI_EMU_REVERB_H

#include "emu_voice.h"

#define EMU_REVERB_BUS 10

typedef struct EmuReverb EmuReverb;

/*
 * Runs the reverb program found in the game's ctaudfx.ko with the presets of its
 * ha10kx.ko. Starts in environment 0. Returns NULL if either file cannot be used.
 */
EmuReverb *emuReverbCreate(const char *ctaudfxPath, const char *ha10kxPath);
void emuReverbFree(EmuReverb *reverb);
/* Clears the tail. Returns false and changes nothing if the environment is not supported. */
bool emuReverbSetEnvironment(EmuReverb *reverb, unsigned int environment);
/* Adds the reverb of bus 10 to the speaker buses 0-5. */
void emuReverbProcess(
    EmuReverb *reverb, float *const buses[EMU_BUS_COUNT], size_t frames, float volume);

#endif
