#ifndef SEGAAPI_EMU_MIXER_H
#define SEGAAPI_EMU_MIXER_H

#include "emu_voice.h"

#define EMU_OUTPUT_CHANNELS 6
#define EMU_MIXER_AHEAD 4096

/* Not thread safe: the caller holds one lock around the mixer and all of its voices. */
typedef struct
{
    EmuVoice **voices;
    size_t voiceCount;
    size_t voiceCapacity;
    uint64_t time;
    float ahead[EMU_BUS_COUNT][EMU_MIXER_AHEAD];
    size_t aheadFrames;
    float outputGain[EMU_OUTPUT_CHANNELS];
    float outputTarget[EMU_OUTPUT_CHANNELS];
} EmuMixer;

void emuMixerInit(EmuMixer *mixer);
void emuMixerFree(EmuMixer *mixer);
bool emuMixerAddVoice(EmuMixer *mixer, EmuVoice *voice);
/* Once this returns, the mixer no longer reads the voice or its samples. */
void emuMixerRemoveVoice(EmuMixer *mixer, EmuVoice *voice);
void emuMixerSetOutputGain(EmuMixer *mixer, unsigned int channel, float gain);

/* Renders one voice up to `time`, at most EMU_MIXER_AHEAD frames early, so that it has read its
   samples exactly that far. The next emuMixerRenderBuses adds the result. */
void emuMixerAdvanceVoice(EmuMixer *mixer, EmuVoice *voice, uint64_t time);
/* Buses 0-5 are the speaker outputs, 10-13 the effect slot inputs. */
void emuMixerRenderBuses(EmuMixer *mixer, float *const buses[EMU_BUS_COUNT], size_t frames);
void emuMixerWriteOutput(
    EmuMixer *mixer, float *const buses[EMU_BUS_COUNT], float *interleaved, size_t frames);

#endif
