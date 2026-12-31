#include "emu_reverb.h"

#include "eaxreverb.h"
#include "emu_effect_level.h"

#include <stdlib.h>

#define BLOCK_FRAMES 256

struct EmuReverb
{
    Fx8010Program *program;
    EaxEnvironment environments[EAX_ENVIRONMENT_COUNT_MAX];
    unsigned int environmentCount;
    float returnLevel;
};

EmuReverb *emuReverbCreate(const char *ctaudfxPath, const char *ha10kxPath)
{
    static const int stubsPerPort[2] = {1, 1};
    EmuReverb *reverb = calloc(1, sizeof(*reverb));
    if (!reverb)
        return NULL;
    reverb->program = fx8010Load(ctaudfxPath, EAX_REVERB_PROGRAM_SYMBOL, stubsPerPort, 2);
    reverb->environmentCount = (unsigned int)eaxReverbLoadPresets(
        ha10kxPath, reverb->environments, EAX_ENVIRONMENT_COUNT_MAX);
    if (!reverb->program || fx8010OutputCount(reverb->program) != EAX_REVERB_OUTPUTS ||
        !emuReverbSetEnvironment(reverb, 0))
    {
        emuReverbFree(reverb);
        return NULL;
    }
    return reverb;
}

void emuReverbFree(EmuReverb *reverb)
{
    if (!reverb)
        return;
    fx8010Free(reverb->program);
    free(reverb);
}

bool emuReverbSetEnvironment(EmuReverb *reverb, unsigned int environment)
{
    if (environment >= reverb->environmentCount ||
        !eaxReverbSupported(&reverb->environments[environment].params))
        return false;
    fx8010ClearTram(reverb->program);
    eaxReverbApply(reverb->program, &reverb->environments[environment].params);
    reverb->returnLevel = (float)reverb->environments[environment].room;
    return true;
}

void emuReverbProcess(
    EmuReverb *reverb, float *const buses[EMU_BUS_COUNT], size_t frames, float volume)
{
    int32_t in[BLOCK_FRAMES * 2];
    int32_t out[BLOCK_FRAMES * EAX_REVERB_OUTPUTS];
    float gain = volume * reverb->returnLevel * EMU_EFFECT_RETURN;

    for (size_t done = 0; done < frames;)
    {
        size_t count = frames - done < BLOCK_FRAMES ? frames - done : BLOCK_FRAMES;
        for (size_t i = 0; i < count; i++)
        {
            float send = buses[EMU_REVERB_BUS][done + i] * EMU_EFFECT_SEND;
            in[i * 2] = in[i * 2 + 1] = fx8010FloatToFixed(send);
        }
        fx8010Run(reverb->program, in, out, (unsigned int)count);
        for (size_t i = 0; i < count; i++)
        {
            /* LF, RF, LR, RR, LS, RS, C, CR, middle, folded as SpeakerSpatializerApollo_5_1 does */
            const int32_t *o = out + i * EAX_REVERB_OUTPUTS;
            float middle = 0.5f * o[8];
            float left = middle + EMU_SQRT_HALF * o[4];
            float right = middle + EMU_SQRT_HALF * o[5];
            float rear = EMU_SQRT_HALF * o[7];
            buses[0][done + i] += gain * (o[0] + left);
            buses[1][done + i] += gain * (o[1] + right);
            buses[2][done + i] += gain * o[6];
            buses[4][done + i] += gain * (o[2] + left + rear);
            buses[5][done + i] += gain * (o[3] + right + rear);
        }
        done += count;
    }
}
