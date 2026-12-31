#ifndef SEGAAPI_EMU_CHORUS_H
#define SEGAAPI_EMU_CHORUS_H

#include "emu_voice.h"

#define EMU_CHORUS_BUS 11

typedef struct EmuChorus EmuChorus;

typedef enum
{
    EMU_CHORUS_SINE,
    EMU_CHORUS_TRIANGLE
} EmuChorusWaveform;

/* Units and ranges of the EAX 4 chorus. */
typedef struct
{
    unsigned int waveform;
    int phase;      /* degrees between the two sides, -180..180 */
    float rate;     /* Hz, 0..5 */
    float depth;    /* 0..1 of the delay */
    float feedback; /* -1..1 */
    float delay;    /* s, 0.0002..0.016 */
} EmuChorusParams;

/*
 * Runs the chorus program found in the game's sblfx.ko. Starts with the EAX defaults, which
 * are also the driver's. Returns NULL if the file cannot be used.
 */
EmuChorus *emuChorusCreate(const char *sblfxPath);
void emuChorusFree(EmuChorus *chorus);
EmuChorusParams emuChorusParams(const EmuChorus *chorus);
/* Returns false and changes nothing if a value is out of range. */
bool emuChorusSetParams(EmuChorus *chorus, const EmuChorusParams *params);
/* Adds the chorus of bus 11 to the front and rear speaker buses. */
void emuChorusProcess(EmuChorus *chorus, float *const buses[EMU_BUS_COUNT], size_t frames, float volume);

#endif
