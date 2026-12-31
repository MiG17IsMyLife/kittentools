#include "emu_mixer.h"

#include <stdlib.h>
#include <string.h>

void emuMixerInit(EmuMixer *mixer)
{
    memset(mixer, 0, sizeof(*mixer));
    for (unsigned int channel = 0; channel < EMU_OUTPUT_CHANNELS; channel++)
        mixer->outputGain[channel] = mixer->outputTarget[channel] = 1.0f;
}

void emuMixerFree(EmuMixer *mixer)
{
    free(mixer->voices);
    memset(mixer, 0, sizeof(*mixer));
}

bool emuMixerAddVoice(EmuMixer *mixer, EmuVoice *voice)
{
    if (mixer->voiceCount == mixer->voiceCapacity)
    {
        size_t capacity = mixer->voiceCapacity ? mixer->voiceCapacity * 2 : 64;
        EmuVoice **voices = realloc(mixer->voices, capacity * sizeof(*voices));
        if (!voices)
            return false;
        mixer->voices = voices;
        mixer->voiceCapacity = capacity;
    }
    voice->rendered = mixer->time;
    mixer->voices[mixer->voiceCount++] = voice;
    return true;
}

void emuMixerRemoveVoice(EmuMixer *mixer, EmuVoice *voice)
{
    for (size_t i = 0; i < mixer->voiceCount; i++)
    {
        if (mixer->voices[i] == voice)
        {
            mixer->voices[i] = mixer->voices[--mixer->voiceCount];
            return;
        }
    }
}

void emuMixerSetOutputGain(EmuMixer *mixer, unsigned int channel, float gain)
{
    if (channel < EMU_OUTPUT_CHANNELS)
        mixer->outputTarget[channel] = gain;
}

void emuMixerAdvanceVoice(EmuMixer *mixer, EmuVoice *voice, uint64_t time)
{
    float *buses[EMU_BUS_COUNT];

    if (time > mixer->time + EMU_MIXER_AHEAD)
        time = mixer->time + EMU_MIXER_AHEAD;
    if (time <= voice->rendered)
        return;
    for (unsigned int bus = 0; bus < EMU_BUS_COUNT; bus++)
        buses[bus] = mixer->ahead[bus];
    emuVoiceRender(voice, mixer->time, time, buses);
    if (time - mixer->time > mixer->aheadFrames)
        mixer->aheadFrames = (size_t)(time - mixer->time);
}

static void takeAhead(EmuMixer *mixer, float *const buses[EMU_BUS_COUNT], size_t frames)
{
    size_t taken = frames < mixer->aheadFrames ? frames : mixer->aheadFrames;
    size_t kept = mixer->aheadFrames - taken;

    for (unsigned int bus = 0; bus < EMU_BUS_COUNT; bus++)
    {
        float *ahead = mixer->ahead[bus];
        if (buses[bus])
        {
            memcpy(buses[bus], ahead, taken * sizeof(float));
            memset(buses[bus] + taken, 0, (frames - taken) * sizeof(float));
        }
        memmove(ahead, ahead + taken, kept * sizeof(float));
        memset(ahead + kept, 0, taken * sizeof(float));
    }
    mixer->aheadFrames = kept;
}

void emuMixerRenderBuses(EmuMixer *mixer, float *const buses[EMU_BUS_COUNT], size_t frames)
{
    takeAhead(mixer, buses, frames);
    for (size_t i = 0; i < mixer->voiceCount; i++)
        emuVoiceRender(mixer->voices[i], mixer->time, mixer->time + frames, buses);
    mixer->time += frames;
}

void emuMixerWriteOutput(
    EmuMixer *mixer, float *const buses[EMU_BUS_COUNT], float *interleaved, size_t frames)
{
    if (frames == 0)
        return;
    for (unsigned int channel = 0; channel < EMU_OUTPUT_CHANNELS; channel++)
    {
        const float *bus = buses[channel];
        float gain = mixer->outputGain[channel];
        float step = (mixer->outputTarget[channel] - gain) / (float)frames;

        for (size_t i = 0; i < frames; i++)
        {
            float value = 0.0f;
            gain += step;
            if (bus)
                value = bus[i] * gain;
            if (value > 1.0f)
                value = 1.0f;
            else if (value < -1.0f)
                value = -1.0f;
            interleaved[i * EMU_OUTPUT_CHANNELS + channel] = value;
        }
        mixer->outputGain[channel] = mixer->outputTarget[channel];
    }
}
