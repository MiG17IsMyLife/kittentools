#include "emu_units.h"

#include <math.h>

#define MAX_SAMPLE_RATE 191997u

/*
 * Register conversions follow ha10kx.ko 2.07 (EMU10KXTransApp, C10KxWaveOutClient). They also
 * wrap where the driver does for values out of range; tests/segaapi/test_driver.c compares them.
 */

static int32_t clampInt(int32_t value, int32_t low, int32_t high)
{
    if (value < low)
        return low;
    return value > high ? high : value;
}

static int32_t wrapMultiply(int32_t value, uint32_t factor)
{
    return (int32_t)((uint32_t)value * factor);
}

/* 2^(value / 2^16 - 16) with a straight line between the octaves. */
static uint32_t straightExp2(int32_t value)
{
    uint32_t shift = 0x10 - (uint32_t)(value >> 16);

    return shift > 31 ? 0 : (((uint32_t)value & 0xffff) | 0x10000) >> shift;
}

uint8_t emuSendLevelToRegister(uint32_t level)
{
    /* The driver's default of 2 headroom bits: every send is lowered by 12 dB. */
    uint32_t value = (level >> 2) + ((level >> 1) & 1);
    unsigned int segment = 0;

    for (uint32_t high = value >> 26; high != 0; high >>= 1)
        segment++;
    return (uint8_t)(segment * 32 + (value >> (segment + 20)));
}

float emuSendRegisterToGain(uint8_t reg)
{
    uint32_t mantissa = reg & 0x1f;
    uint32_t segment = reg >> 5;
    uint32_t linear;

    if (reg == 0xff)
        linear = 0xffff;
    else if (segment == 0)
        linear = mantissa << 4;
    else
        linear = (mantissa | 0x20) << (segment + 3);
    /* 0x4000 is what a full-scale send becomes after the headroom shift. */
    return (float)linear / 0x4000;
}

static uint32_t limitSampleRate(uint32_t sampleRate)
{
    return sampleRate > MAX_SAMPLE_RATE ? MAX_SAMPLE_RATE : sampleRate;
}

uint32_t emuSampleRateToLinearPitch(uint32_t sampleRate)
{
    sampleRate = limitSampleRate(sampleRate);
    return ((EMU_SAMPLE_RATE - 1 + sampleRate * EMU_PITCH_UNITY) / EMU_SAMPLE_RATE) & 0xffff;
}

uint32_t emuSampleRateToLogPitch(uint32_t sampleRate)
{
    /* As in the driver: a logarithm of 128 straight lines per octave, 2^20 to the octave. */
    const uint32_t scale = 0x200009b8 / EMU_SAMPLE_RATE;
    uint32_t value = limitSampleRate(sampleRate) * scale;
    int32_t octave = 31;

    if (value == 0)
        return 0;
    for (; (value & 0x80000000) == 0; value <<= 1)
        octave--;
    uint32_t line = (value >> 24) & 0x7f;
    int32_t start = (int32_t)floor(0x100000 * log2(1.0 + line / 128.0));
    int32_t end = (int32_t)floor(0x100000 * log2(1.0 + (line + 1) / 128.0));
    int32_t slope = (end - start) / 128 + 1;
    int32_t reg = octave * 0x100000 + start + slope * (int32_t)((value >> 17) & 0x7f) - 0xf00000;
    return (uint32_t)clampInt(reg >> 8, 0, 0xffff);
}

uint32_t emuCentsToLogPitch(int32_t cents)
{
    return (uint32_t)clampInt(wrapMultiply(cents, 0x36a) >> 8, 0, 0xffff);
}

int32_t emuLogPitchToCents(uint32_t reg)
{
    return (int32_t)((reg << 8) / 0x36a);
}

/* Guess: the chip does this conversion itself; it is taken as exact. */
uint32_t emuLogPitchToLinearPitch(uint32_t reg)
{
    double pitch = EMU_PITCH_UNITY * exp2(((double)reg - 0xe000) / 4096.0);

    return pitch > 0xffff ? 0xffff : (uint32_t)(pitch + 0.5);
}

uint32_t emuCentibelsToAttenuation(int32_t centibels)
{
    return (uint32_t)clampInt(wrapMultiply(centibels, 17) >> 6, 0, 0xff);
}

float emuAttenuationToGain(uint32_t reg)
{
    return powf(10.0f, -0.375f * (float)reg / 20.0f);
}

uint32_t emuTimeCentsToDelay(int32_t timeCents)
{
    int32_t value = wrapMultiply(timeCents, 0x37);
    int32_t offset = (int32_t)((uint32_t)value + 0xa8d5c);

    if (value <= -660000)
        return 0x8000;
    if (0x10 - (uint32_t)(offset >> 16) > 31)
        return 0;
    return (uint32_t)clampInt(0x8000 - (int32_t)straightExp2(offset), 0, 0x8000);
}

uint32_t emuTimeCentsToAttack(int32_t timeCents)
{
    if (timeCents < -699)
        return (uint32_t)clampInt((int16_t)(6 - timeCents / 75), 1, 0x7f);

    uint32_t step = (uint32_t)((int32_t)((uint32_t)timeCents + 600) / 150);
    uint32_t octave = step >> 3;
    uint32_t reg = octave < 32 ? ((~step & 7) | 8) >> octave : 0;
    return (uint32_t)clampInt((int32_t)reg, 1, 0x7f);
}

uint32_t emuTimeCentsToHold(int32_t timeCents)
{
    int32_t offset = (int32_t)((uint32_t)wrapMultiply(timeCents, 0x36) + 0x382ce);

    if (offset < -0x80e8)
        return 0x7f;
    if (offset < 0)
        return 0x7e;
    if ((offset >> 16) > 0x10)
        return 0;
    return (uint32_t)clampInt((int16_t)(0x7f - straightExp2(offset)), 0, 0x7f);
}

uint32_t emuTimeCentsToDecayRelease(int32_t timeCents)
{
    if (timeCents < 0x673)
        return (uint32_t)clampInt((int16_t)(0x26 - timeCents / 75), 0, 0x7f);

    uint32_t step = (uint32_t)((timeCents - 0x672) / 150);
    uint32_t octave = step >> 3;
    return octave < 32 ? ((~step & 7) | 8) >> octave : 0;
}

uint32_t emuPermilleToSustain(int32_t permille)
{
    if (permille >= 1000)
        return 0;
    if (permille >= 0x3e4)
        return 1;
    return (uint32_t)clampInt(0x7f - permille / 8, 0, 0x7f);
}

uint32_t emuCentsToFilterCutoff(int32_t cents)
{
    return (uint32_t)clampInt((int16_t)(cents / 29 - 0x99), 0, 0xff);
}

uint32_t emuCentibelsToFilterQ(int32_t centibels)
{
    return (uint32_t)clampInt((int16_t)centibels / 12, 0, 15);
}

uint32_t emuCentsToLfoFrequency(int32_t cents)
{
    int32_t offset = (int32_t)((uint32_t)wrapMultiply(cents, 0x37) + 0x77ba2);

    if (offset <= 0)
        return 0;
    return (uint32_t)clampInt((int32_t)(straightExp2(offset) & 0xffff), 0, 0xff);
}

static int32_t modulationDepth(int32_t value)
{
    return clampInt(value >> 16, -0x80, 0x7f);
}

int32_t emuCentsToPitchModulation(int32_t cents)
{
    return modulationDepth(wrapMultiply(cents, 0x1b4f));
}

int32_t emuCentsToLfoFilterModulation(int32_t cents)
{
    return modulationDepth(wrapMultiply(cents, 0x919));
}

int32_t emuCentsToEnvelopeFilterModulation(int32_t cents)
{
    return modulationDepth(wrapMultiply(cents, 0x48d));
}

int32_t emuCentibelsToLfoAttenuationModulation(int32_t centibels)
{
    return clampInt((int16_t)centibels, -0x80, 0x7f);
}

float emuFilterCutoffToHertz(float reg)
{
    /* Cent 0 is MIDI key 0. */
    return 8.1757989f * exp2f((reg + 0x99) * 29.0f / 1200.0f);
}

float emuFilterQToDecibels(uint32_t reg)
{
    return 1.2f * (float)reg;
}

uint32_t emuLfoPhaseStep(uint32_t reg)
{
    return reg << 12;
}

static uint32_t envelopeRate(uint32_t reg)
{
    if (reg < 16)
        return reg + 1;
    return (17 + (reg & 15)) << ((reg >> 4) - 1);
}

uint32_t emuDelaySamples(uint32_t reg)
{
    return reg < 0x8000 ? (0x8000 - reg) * 32 : 0;
}

uint32_t emuAttackSamples(uint32_t reg)
{
    return (1u << 19) / envelopeRate(reg);
}

uint32_t emuHoldSamples(uint32_t reg)
{
    return reg < 0x7f ? (0x7f - reg) * 4096 : 0;
}

uint32_t emuDecayReleaseSamples(uint32_t reg)
{
    return (1u << 21) / envelopeRate(reg);
}

float emuSustainToGain(uint32_t reg)
{
    return powf(10.0f, -0.75f * (float)(0x7f - reg) / 20.0f);
}
