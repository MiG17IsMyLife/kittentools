#include "emu_chorus.h"

#include "emu_effect_level.h"
#include "emu_units.h"
#include "fx8010.h"

#include <math.h>
#include <stdlib.h>

/*
 * Parameters are set as Chorus in sblfx.ko does, except that a new delay or depth takes
 * effect at once, where the driver crossfades to it.
 */

#define PROGRAM_SYMBOL "_ZN6Chorus15m_FXProgramTextE"
#define OUTPUTS 2
#define BLOCK_FRAMES 256
#define PI 3.1415926535

#define ZERO 0x2000
#define TWO 0x2002
#define MINUS_ONE 0x2021

#define FEEDBACK 0x8003
#define DEPTH_A 0x8004
#define DEPTH_B 0x8005
#define RATE 0x8006
#define LFO_LEFT 0x8007
#define LFO_RIGHT 0x8008
#define OSCILLATOR_A 0x800a
#define OSCILLATOR_B 0x800b
#define TAP_A 0x800f
#define TAP_B 0x8011
#define ADDRESS_LEFT_A 0x8013
#define ADDRESS_RIGHT_A 0x8019

struct EmuChorus
{
    Fx8010Program *program;
    EmuChorusParams params;
};

static void setWaveform(Fx8010Program *program, unsigned int waveform)
{
    if (waveform == EMU_CHORUS_SINE)
    {
        fx8010SetInstruction(program, 4, FX8010_MACS, OSCILLATOR_A, OSCILLATOR_A, RATE, OSCILLATOR_B);
        fx8010SetInstruction(program, 5, FX8010_MACS1, OSCILLATOR_B, OSCILLATOR_B, RATE, OSCILLATOR_A);
        fx8010SetInstruction(program, 6, FX8010_MACS, LFO_LEFT, OSCILLATOR_A, ZERO, ZERO);
        fx8010SetInstruction(program, 7, FX8010_MACS, LFO_RIGHT, OSCILLATOR_B, ZERO, ZERO);
        fx8010SetInstruction(program, 8, FX8010_MACS, LFO_LEFT, LFO_LEFT, ZERO, ZERO);
        fx8010SetInstruction(program, 9, FX8010_MACS, LFO_RIGHT, LFO_RIGHT, ZERO, ZERO);
    }
    else
    {
        fx8010SetInstruction(program, 4, FX8010_MACW1, OSCILLATOR_A, OSCILLATOR_A, RATE, MINUS_ONE);
        fx8010SetInstruction(program, 5, FX8010_MACW1, OSCILLATOR_B, OSCILLATOR_B, RATE, MINUS_ONE);
        fx8010SetInstruction(program, 6, FX8010_TSTNEG, LFO_LEFT, OSCILLATOR_A, OSCILLATOR_A, ZERO);
        fx8010SetInstruction(program, 7, FX8010_TSTNEG, LFO_RIGHT, OSCILLATOR_B, OSCILLATOR_B, ZERO);
        fx8010SetInstruction(program, 8, FX8010_MACINTS, LFO_LEFT, MINUS_ONE, LFO_LEFT, TWO);
        fx8010SetInstruction(program, 9, FX8010_MACINTS, LFO_RIGHT, MINUS_ONE, LFO_RIGHT, TWO);
    }
    fx8010SetGpr(program, OSCILLATOR_A, 0);
    fx8010SetGpr(program, OSCILLATOR_B, waveform == EMU_CHORUS_SINE ? INT32_MAX : 0x40000000);
}

static void setRate(Fx8010Program *program, unsigned int waveform, double rate)
{
    double step = waveform == EMU_CHORUS_SINE ? 2.0 * sin(PI * rate / EMU_SAMPLE_RATE)
                                              : 2.0 * rate / EMU_SAMPLE_RATE;

    fx8010SetGprFloat(program, RATE, step);
}

/* The driver only knows steps of 90 degrees. */
static void setPhase(Fx8010Program *program, int phase)
{
    static const struct
    {
        uint8_t leftOp;
        uint8_t rightOp;
        uint16_t rightLfo;
    } settings[] = {
        {FX8010_MACS, FX8010_MACS1, LFO_LEFT}, {FX8010_MACS, FX8010_MACS1, LFO_RIGHT},
        {FX8010_MACS, FX8010_MACS, LFO_LEFT},  {FX8010_MACS, FX8010_MACS, LFO_RIGHT},
        {FX8010_MACS1, FX8010_MACS, LFO_LEFT},
    };
    int index = (phase + 180) / 90;

    fx8010SetInstruction(
        program, 16, settings[index].leftOp, ADDRESS_LEFT_A, TAP_A, LFO_LEFT, DEPTH_A);
    fx8010SetInstruction(
        program, 19, settings[index].rightOp, ADDRESS_RIGHT_A, TAP_A, settings[index].rightLfo, DEPTH_A);
}

static void setDelay(Fx8010Program *program, float delay, float depth)
{
    /* The driver holds these as floats in ms and %. volatile: x87 code would keep more bits, and
       the truncation below then lose a sample. */
    volatile float milliseconds = delay * 1000.0f;
    volatile float percent = depth * 100.0f;
    double samples = (double)milliseconds * EMU_SAMPLE_RATE / 1000.0;
    int32_t swing = (int32_t)(percent / 100.0 * samples) << 11;
    int32_t tap = (int32_t)(samples + 2.0) << 11;

    fx8010SetGpr(program, DEPTH_A, swing);
    fx8010SetGpr(program, DEPTH_B, swing);
    fx8010SetGpr(program, TAP_A, tap);
    fx8010SetGpr(program, TAP_B, tap);
}

static void apply(EmuChorus *chorus, bool restartOscillator)
{
    const EmuChorusParams *params = &chorus->params;

    if (restartOscillator)
        setWaveform(chorus->program, params->waveform);
    setRate(chorus->program, params->waveform, params->rate);
    setPhase(chorus->program, params->phase);
    fx8010SetGprFloat(chorus->program, FEEDBACK, params->feedback);
    setDelay(chorus->program, params->delay, params->depth);
}

EmuChorus *emuChorusCreate(const char *sblfxPath)
{
    EmuChorus *chorus = calloc(1, sizeof(*chorus));

    if (!chorus)
        return NULL;
    chorus->program = fx8010Load(sblfxPath, PROGRAM_SYMBOL, NULL, 0);
    if (!chorus->program || fx8010InputCount(chorus->program) != 2 ||
        fx8010OutputCount(chorus->program) != OUTPUTS)
    {
        emuChorusFree(chorus);
        return NULL;
    }
    chorus->params = (EmuChorusParams){.waveform = EMU_CHORUS_TRIANGLE,
                                       .phase = 90,
                                       .rate = 1.1f,
                                       .depth = 0.1f,
                                       .feedback = 0.25f,
                                       .delay = 0.016f};
    apply(chorus, true);
    return chorus;
}

void emuChorusFree(EmuChorus *chorus)
{
    if (!chorus)
        return;
    fx8010Free(chorus->program);
    free(chorus);
}

EmuChorusParams emuChorusParams(const EmuChorus *chorus)
{
    return chorus->params;
}

static bool inRange(float value, float low, float high)
{
    return value >= low && value <= high;
}

bool emuChorusSetParams(EmuChorus *chorus, const EmuChorusParams *params)
{
    bool newWaveform = params->waveform != chorus->params.waveform;

    if (params->waveform > EMU_CHORUS_TRIANGLE || params->phase < -180 || params->phase > 180 ||
        !inRange(params->rate, 0.0f, 5.0f) || !inRange(params->depth, 0.0f, 1.0f) ||
        !inRange(params->feedback, -1.0f, 1.0f) || !inRange(params->delay, 0.0002f, 0.016f))
        return false;
    chorus->params = *params;
    apply(chorus, newWaveform);
    return true;
}

void emuChorusProcess(EmuChorus *chorus, float *const buses[EMU_BUS_COUNT], size_t frames, float volume)
{
    int32_t in[BLOCK_FRAMES * 2];
    int32_t out[BLOCK_FRAMES * OUTPUTS];
    float gain = volume * EMU_EFFECT_RETURN;

    for (size_t done = 0; done < frames;)
    {
        size_t count = frames - done < BLOCK_FRAMES ? frames - done : BLOCK_FRAMES;
        for (size_t i = 0; i < count; i++)
        {
            float send = buses[EMU_CHORUS_BUS][done + i] * EMU_EFFECT_SEND;
            in[i * 2] = in[i * 2 + 1] = fx8010FloatToFixed(send);
        }
        fx8010Run(chorus->program, in, out, (unsigned int)count);
        for (size_t i = 0; i < count; i++)
        {
            /* MixerEax4 returns slot 1 as stereo wave sound, which it plays on the front and,
               with CMSS at its default (off), equally on the rear. */
            float left = gain * (float)out[i * OUTPUTS];
            float right = gain * (float)out[i * OUTPUTS + 1];
            buses[0][done + i] += left;
            buses[1][done + i] += right;
            buses[4][done + i] += left;
            buses[5][done + i] += right;
        }
        done += count;
    }
}
