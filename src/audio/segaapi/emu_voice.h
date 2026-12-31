#ifndef SEGAAPI_EMU_VOICE_H
#define SEGAAPI_EMU_VOICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EMU_VOICE_CHANNELS 2
#define EMU_VOICE_SENDS 7
#define EMU_BUS_COUNT 14
#define EMU_ROUTE_UNUSED 0xffffffffu
#define EMU_INTERPOLATION_TAPS 8

typedef enum
{
    EMU_REG_PITCH,       /* linear, EMU_PITCH_UNITY plays at 48 kHz */
    EMU_REG_LOOP_START,  /* frames */
    EMU_REG_LOOP_END,    /* frames */
    EMU_REG_END,         /* frames; ignored while playing */
    EMU_REG_LOOP_STATE,
    EMU_REG_ATTENUATION, /* synth voices only */
    EMU_REG_ENV_DELAY,
    EMU_REG_ENV_ATTACK,
    EMU_REG_ENV_HOLD,
    EMU_REG_ENV_DECAY,
    EMU_REG_ENV_SUSTAIN,
    EMU_REG_ENV_RELEASE,
    EMU_REG_FILTER_CUTOFF, /* synth voices only, as is all modulation */
    EMU_REG_FILTER_Q,
    EMU_REG_MOD_ENV_DELAY,
    EMU_REG_MOD_ENV_ATTACK,
    EMU_REG_MOD_ENV_HOLD,
    EMU_REG_MOD_ENV_DECAY,
    EMU_REG_MOD_ENV_SUSTAIN,
    EMU_REG_MOD_ENV_RELEASE,
    EMU_REG_MOD_ENV_TO_PITCH,
    EMU_REG_MOD_ENV_TO_FILTER,
    EMU_REG_MOD_LFO_DELAY,
    EMU_REG_MOD_LFO_FREQUENCY,
    EMU_REG_MOD_LFO_TO_PITCH,
    EMU_REG_MOD_LFO_TO_FILTER,
    EMU_REG_MOD_LFO_TO_VOLUME,
    EMU_REG_VIB_LFO_DELAY,
    EMU_REG_VIB_LFO_FREQUENCY,
    EMU_REG_VIB_LFO_TO_PITCH,
    EMU_REG_CHANNEL_VOLUME, /* 0..0xffff, voices without a synth envelope only */
    EMU_REG_SEND_ROUTE,     /* bus number or EMU_ROUTE_UNUSED */
    EMU_REG_SEND_LEVEL      /* emuSendLevelToRegister */
} EmuRegister;

typedef enum
{
    EMU_ENV_DELAY,
    EMU_ENV_ATTACK,
    EMU_ENV_HOLD,
    EMU_ENV_DECAY,
    EMU_ENV_SUSTAIN,
    EMU_ENV_RELEASE
} EmuEnvelopeStage;

typedef struct
{
    uint32_t delay;
    uint32_t attack;
    uint32_t hold;
    uint32_t decay;
    uint32_t sustain;
    uint32_t release;
    bool linear; /* falls linearly instead of in dB */

    EmuEnvelopeStage stage;
    uint32_t samplesLeft;
    float level;
    float step;
    float target;
} EmuEnvelope;

typedef struct
{
    uint32_t delay;
    uint32_t frequency;

    uint32_t samplesLeft;
    uint32_t phase;
} EmuLfo;

/* Depths are signed 8-bit registers. */
typedef struct
{
    int32_t envelopeToPitch;
    int32_t envelopeToFilter;
    int32_t lfoToPitch;
    int32_t lfoToFilter;
    int32_t lfoToVolume;
    int32_t vibratoToPitch;
} EmuModulation;

typedef struct
{
    bool active;
    float b0;
    float a1;
    float a2;
    float z[EMU_VOICE_CHANNELS][2];
} EmuFilter;

typedef struct
{
    uint32_t pitch;
    uint32_t loopStart;
    uint32_t loopEnd;
    uint32_t end;
    bool loopEnabled;
    uint32_t attenuation;
    EmuEnvelope volumeEnvelope;
    EmuEnvelope modEnvelope;
    EmuLfo modLfo;
    EmuLfo vibratoLfo;
    EmuModulation modulation;
    uint32_t filterCutoff;
    uint32_t filterQ;
    uint32_t channelVolume[EMU_VOICE_CHANNELS];
    uint32_t route[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];
    uint8_t sendLevel[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];

    bool playing;
    bool looping;
    uint32_t position;
    uint32_t fetchPosition;
    uint32_t fraction;
    uint32_t tapFrame[EMU_INTERPOLATION_TAPS];
    float tap[EMU_VOICE_CHANNELS][EMU_INTERPOLATION_TAPS];

    uint32_t modulatedPitch;
    float tremoloGain;
    EmuFilter filter;
    uint32_t modulationSamplesLeft;

    float gain[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];
    float gainStep[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];
    uint32_t gainSamplesLeft;
} EmuVoiceState;

typedef struct EmuVoiceCommand EmuVoiceCommand;

typedef struct
{
    const int16_t *samples;
    uint32_t frameCount;
    unsigned int channels;
    bool synth;
    EmuVoiceState state;
    uint64_t rendered;
    EmuVoiceCommand *commands;
    size_t commandFirst;
    size_t commandCount;
    size_t commandCapacity;
    uint64_t lastCommandTime;
} EmuVoice;

typedef struct
{
    bool playing;
    uint32_t position;
} EmuVoiceStatus;

/* The voice reads samples straight from the caller's memory while it plays, as the board did
   by DMA, so that memory must stay valid until emuVoiceFree. */
void emuVoiceInit(
    EmuVoice *voice, const int16_t *samples, uint32_t frameCount, unsigned int channels, bool synth);
void emuVoiceFree(EmuVoice *voice);

/* Every call below takes effect at an absolute 48 kHz sample time. They return false only when
   the command cannot be stored. */
bool emuVoicePlay(EmuVoice *voice, uint64_t time);
bool emuVoiceStop(EmuVoice *voice, uint64_t time);
bool emuVoicePause(EmuVoice *voice, uint64_t time);
bool emuVoiceRelease(EmuVoice *voice, uint64_t time);
bool emuVoiceSetPosition(EmuVoice *voice, uint64_t time, uint32_t frame);
bool emuVoiceWrite(EmuVoice *voice, uint64_t time, EmuRegister reg, uint32_t value);
bool emuVoiceWriteChannel(EmuVoice *voice, uint64_t time, unsigned int channel, uint32_t volume);
bool emuVoiceWriteSend(
    EmuVoice *voice, uint64_t time, EmuRegister reg, unsigned int channel, unsigned int send,
    uint32_t value);

/* Adds the time from voice->rendered up to `end` to the buses, whose first frame is `origin`. */
void emuVoiceRender(
    EmuVoice *voice, uint64_t origin, uint64_t end, float *const buses[EMU_BUS_COUNT]);
EmuVoiceStatus emuVoiceStatusAt(const EmuVoice *voice, uint64_t time);

#endif
