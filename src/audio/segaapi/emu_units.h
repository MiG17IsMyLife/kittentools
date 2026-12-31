#ifndef SEGAAPI_EMU_UNITS_H
#define SEGAAPI_EMU_UNITS_H

#include <stdint.h>

#define EMU_SAMPLE_RATE 48000u
#define EMU_PITCH_UNITY 0x4000u
#define EMU_PITCH_FRACTION_BITS 14

uint8_t emuSendLevelToRegister(uint32_t level);
float emuSendRegisterToGain(uint8_t reg);

uint32_t emuSampleRateToLinearPitch(uint32_t sampleRate);
uint32_t emuSampleRateToLogPitch(uint32_t sampleRate);
uint32_t emuCentsToLogPitch(int32_t cents);
int32_t emuLogPitchToCents(uint32_t reg);
uint32_t emuLogPitchToLinearPitch(uint32_t reg);

uint32_t emuCentibelsToAttenuation(int32_t centibels);
float emuAttenuationToGain(uint32_t reg);

uint32_t emuTimeCentsToDelay(int32_t timeCents);
uint32_t emuTimeCentsToAttack(int32_t timeCents);
uint32_t emuTimeCentsToHold(int32_t timeCents);
uint32_t emuTimeCentsToDecayRelease(int32_t timeCents);
uint32_t emuPermilleToSustain(int32_t permille);

uint32_t emuCentsToFilterCutoff(int32_t cents);
uint32_t emuCentibelsToFilterQ(int32_t centibels);
uint32_t emuCentsToLfoFrequency(int32_t cents);
/* Modulation depths are signed 8-bit registers. */
int32_t emuCentsToPitchModulation(int32_t cents);
int32_t emuCentsToLfoFilterModulation(int32_t cents);
int32_t emuCentsToEnvelopeFilterModulation(int32_t cents);
int32_t emuCentibelsToLfoAttenuationModulation(int32_t centibels);

float emuFilterCutoffToHertz(float reg);
float emuFilterQToDecibels(uint32_t reg);
/* 2^32 is one cycle. */
uint32_t emuLfoPhaseStep(uint32_t reg);

uint32_t emuDelaySamples(uint32_t reg);
uint32_t emuAttackSamples(uint32_t reg);
uint32_t emuHoldSamples(uint32_t reg);
uint32_t emuDecayReleaseSamples(uint32_t reg);
float emuSustainToGain(uint32_t reg);

#endif
