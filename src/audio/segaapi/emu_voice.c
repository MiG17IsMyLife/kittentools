#include "emu_voice.h"

#include "emu_units.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FRACTION_ONE (1u << EMU_PITCH_FRACTION_BITS)
#define CURRENT_TAP 3
#define FRAME_AFTER_END 0xffffffffu
#define KERNEL_PHASE_BITS 10
#define KERNEL_PHASES (1u << KERNEL_PHASE_BITS)

/* Guess: the chip slides volumes to their new value; its speed is not known. */
#define GAIN_RAMP_SAMPLES 64

/* The envelope generator covers 96 dB. */
#define ENVELOPE_RANGE_DB 96.0f
#define ENVELOPE_SILENCE 1.5848932e-5f

/* Full-scale modulation depths, from the EMU8000 programmer's guide. The factors in the driver's
   conversions agree with them. */
#define MODULATION_FULL_SCALE 128.0f
#define PITCH_DEPTH_OCTAVES 1.0f
#define LFO_FILTER_DEPTH_CENTS 3600.0f
#define ENVELOPE_FILTER_DEPTH_CENTS 7200.0f
#define TREMOLO_DEPTH_DB 12.0f
#define FILTER_CENTS_PER_STEP 29.0f

/* Guess: how often the chip applies its modulation sources is not known. */
#define MODULATION_INTERVAL 32

typedef enum
{
    COMMAND_PLAY,
    COMMAND_STOP,
    COMMAND_PAUSE,
    COMMAND_RELEASE,
    COMMAND_SET_POSITION,
    COMMAND_WRITE
} CommandType;

struct EmuVoiceCommand
{
    uint64_t time;
    CommandType type;
    EmuRegister reg;
    uint8_t channel;
    uint8_t send;
    uint32_t value;
};

/* Guess: the chip uses 8-point interpolation, but the contents of its ROM are not known, so this
   is a Kaiser-windowed sinc. */
static float kernel[KERNEL_PHASES + 1][EMU_INTERPOLATION_TAPS];
static bool kernelReady;

static double besselI0(double x)
{
    double sum = 1.0;
    double term = 1.0;

    for (int k = 1; k < 32; k++)
    {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

static void buildKernel(void)
{
    const double pi = 3.14159265358979323846;
    const double beta = 6.0;
    const double halfWidth = EMU_INTERPOLATION_TAPS / 2.0;

    if (kernelReady)
        return;
    for (unsigned int phase = 0; phase <= KERNEL_PHASES; phase++)
    {
        double weights[EMU_INTERPOLATION_TAPS];
        double sum = 0.0;

        for (int tap = 0; tap < EMU_INTERPOLATION_TAPS; tap++)
        {
            double x = tap - CURRENT_TAP - (double)phase / KERNEL_PHASES;
            double ratio = x / halfWidth;
            double sinc = x == 0.0 ? 1.0 : sin(pi * x) / (pi * x);
            double window = fabs(ratio) >= 1.0
                                ? 0.0
                                : besselI0(beta * sqrt(1.0 - ratio * ratio)) / besselI0(beta);
            weights[tap] = sinc * window;
            sum += weights[tap];
        }
        for (int tap = 0; tap < EMU_INTERPOLATION_TAPS; tap++)
            kernel[phase][tap] = (float)(weights[tap] / sum);
    }
    kernelReady = true;
}

static float interpolate(const float *tap, uint32_t fraction)
{
    if (fraction == 0)
        return tap[CURRENT_TAP];

    const unsigned int shift = EMU_PITCH_FRACTION_BITS - KERNEL_PHASE_BITS;
    const float *low = kernel[fraction >> shift];
    const float *high = kernel[(fraction >> shift) + 1];
    float blend = (float)(fraction & ((1u << shift) - 1)) / (float)(1u << shift);
    float a = 0.0f;
    float b = 0.0f;

    for (int i = 0; i < EMU_INTERPOLATION_TAPS; i++)
    {
        a += tap[i] * low[i];
        b += tap[i] * high[i];
    }
    return a + (b - a) * blend;
}

static float targetGain(const EmuVoice *voice, const EmuVoiceState *s, unsigned int channel, unsigned int send)
{
    /* Guess: on a synth voice the envelope generator drives the volume register, so the
       attenuation counts and the channel volume does not. */
    float volume = voice->synth ? emuAttenuationToGain(s->attenuation)
                                : (float)s->channelVolume[channel] / 0xffff;

    return volume * emuSendRegisterToGain(s->sendLevel[channel][send]);
}

static void updateGains(const EmuVoice *voice, EmuVoiceState *s, bool immediately)
{
    s->gainSamplesLeft = immediately ? 0 : GAIN_RAMP_SAMPLES;
    for (unsigned int channel = 0; channel < voice->channels; channel++)
    {
        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
        {
            float target = targetGain(voice, s, channel, send);
            if (immediately)
                s->gain[channel][send] = target;
            else
                s->gainStep[channel][send] =
                    (target - s->gain[channel][send]) / GAIN_RAMP_SAMPLES;
        }
    }
}

static void advanceGains(const EmuVoice *voice, EmuVoiceState *s)
{
    if (s->gainSamplesLeft == 0)
        return;
    if (--s->gainSamplesLeft == 0)
    {
        updateGains(voice, s, true);
        return;
    }
    for (unsigned int channel = 0; channel < voice->channels; channel++)
        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
            s->gain[channel][send] += s->gainStep[channel][send];
}

/* Guess: the attack is linear in amplitude. The volume envelope falls linearly in dB, the
   modulation envelope linearly in value, as the driver's sustain conversion suggests. */
static float fallStep(const EmuEnvelope *envelope, uint32_t reg)
{
    float samples = (float)emuDecayReleaseSamples(reg);

    return envelope->linear ? 1.0f / samples : powf(10.0f, -ENVELOPE_RANGE_DB / 20.0f / samples);
}

static float sustainLevel(const EmuEnvelope *envelope)
{
    return envelope->linear ? (float)envelope->sustain / 0x7f : emuSustainToGain(envelope->sustain);
}

static void fall(EmuEnvelope *envelope)
{
    if (envelope->linear)
        envelope->level = fmaxf(envelope->level - envelope->step, 0.0f);
    else
        envelope->level *= envelope->step;
}

static void enterEnvelopeStage(EmuEnvelope *envelope, EmuEnvelopeStage stage)
{
    envelope->stage = stage;
    switch (stage)
    {
    case EMU_ENV_DELAY:
        envelope->level = 0.0f;
        envelope->samplesLeft = emuDelaySamples(envelope->delay);
        if (envelope->samplesLeft == 0)
            enterEnvelopeStage(envelope, EMU_ENV_ATTACK);
        break;
    case EMU_ENV_ATTACK:
        envelope->samplesLeft = emuAttackSamples(envelope->attack);
        envelope->step = 1.0f / (float)envelope->samplesLeft;
        break;
    case EMU_ENV_HOLD:
        envelope->level = 1.0f;
        envelope->samplesLeft = emuHoldSamples(envelope->hold);
        if (envelope->samplesLeft == 0)
            enterEnvelopeStage(envelope, EMU_ENV_DECAY);
        break;
    case EMU_ENV_DECAY:
        envelope->step = fallStep(envelope, envelope->decay);
        envelope->target = sustainLevel(envelope);
        if (envelope->level <= envelope->target)
            enterEnvelopeStage(envelope, EMU_ENV_SUSTAIN);
        break;
    case EMU_ENV_SUSTAIN:
        envelope->level = sustainLevel(envelope);
        break;
    case EMU_ENV_RELEASE:
        envelope->step = fallStep(envelope, envelope->release);
        break;
    }
}

static void advanceEnvelope(EmuEnvelope *envelope)
{
    switch (envelope->stage)
    {
    case EMU_ENV_DELAY:
        if (--envelope->samplesLeft == 0)
            enterEnvelopeStage(envelope, EMU_ENV_ATTACK);
        break;
    case EMU_ENV_ATTACK:
        envelope->level += envelope->step;
        if (--envelope->samplesLeft == 0)
            enterEnvelopeStage(envelope, EMU_ENV_HOLD);
        break;
    case EMU_ENV_HOLD:
        if (--envelope->samplesLeft == 0)
            enterEnvelopeStage(envelope, EMU_ENV_DECAY);
        break;
    case EMU_ENV_DECAY:
        fall(envelope);
        if (envelope->level <= envelope->target)
            enterEnvelopeStage(envelope, EMU_ENV_SUSTAIN);
        break;
    case EMU_ENV_SUSTAIN:
        break;
    case EMU_ENV_RELEASE:
        fall(envelope);
        break;
    }
}

static void startLfo(EmuLfo *lfo)
{
    lfo->samplesLeft = emuDelaySamples(lfo->delay);
    lfo->phase = 0;
}

static void advanceLfo(EmuLfo *lfo)
{
    if (lfo->samplesLeft > 0)
        lfo->samplesLeft--;
    else
        lfo->phase += emuLfoPhaseStep(lfo->frequency);
}

/* A triangle that starts at 0 and rises first. */
static float lfoLevel(const EmuLfo *lfo)
{
    float phase = (float)(lfo->phase >> 8) / 16777216.0f;

    if (phase < 0.25f)
        return 4.0f * phase;
    return phase < 0.75f ? 2.0f - 4.0f * phase : 4.0f * phase - 4.0f;
}

/* Guess: the guide gives the cutoff, the resonance and that the filter is transparent when fully
   open without resonance. That it is a 2-pole low pass comes from the SoundFont specification the
   chip was made for; the chip's own arithmetic is not known. */
static void setFilter(EmuFilter *filter, float cutoff, uint32_t q)
{
    if (cutoff >= 255.0f && q == 0)
    {
        memset(filter, 0, sizeof(*filter));
        return;
    }

    float w = 2.0f * 3.14159265f * emuFilterCutoffToHertz(cutoff) / EMU_SAMPLE_RATE;
    float resonance = powf(10.0f, emuFilterQToDecibels(q) / 20.0f) * 0.70710678f;
    float alpha = sinf(w) / (2.0f * resonance);
    float scale = 1.0f / (1.0f + alpha);

    filter->active = true;
    filter->b0 = (1.0f - cosf(w)) * 0.5f * scale;
    filter->a1 = -2.0f * cosf(w) * scale;
    filter->a2 = (1.0f - alpha) * scale;
}

static float runFilter(EmuFilter *filter, unsigned int channel, float in)
{
    float *z = filter->z[channel];
    float out = filter->b0 * in + z[0];

    z[0] = 2.0f * filter->b0 * in - filter->a1 * out + z[1];
    z[1] = filter->b0 * in - filter->a2 * out;
    return out;
}

static void applyModulation(EmuVoiceState *s)
{
    const EmuModulation *m = &s->modulation;
    float envelope = s->modEnvelope.level / MODULATION_FULL_SCALE;
    float lfo = lfoLevel(&s->modLfo) / MODULATION_FULL_SCALE;
    float vibrato = lfoLevel(&s->vibratoLfo) / MODULATION_FULL_SCALE;

    s->modulationSamplesLeft = MODULATION_INTERVAL;

    s->modulatedPitch = s->pitch;
    if (m->envelopeToPitch || m->lfoToPitch || m->vibratoToPitch)
    {
        float octaves = PITCH_DEPTH_OCTAVES * (envelope * m->envelopeToPitch +
                                               lfo * m->lfoToPitch + vibrato * m->vibratoToPitch);
        s->modulatedPitch = (uint32_t)fminf((float)s->pitch * exp2f(octaves) + 0.5f, 65535.0f);
    }

    s->tremoloGain =
        m->lfoToVolume ? powf(10.0f, TREMOLO_DEPTH_DB / 20.0f * lfo * m->lfoToVolume) : 1.0f;

    float cents = envelope * m->envelopeToFilter * ENVELOPE_FILTER_DEPTH_CENTS +
                  lfo * m->lfoToFilter * LFO_FILTER_DEPTH_CENTS;
    float cutoff = (float)s->filterCutoff + cents / FILTER_CENTS_PER_STEP;
    setFilter(&s->filter, fminf(fmaxf(cutoff, 0.0f), 255.0f), s->filterQ);
}

static void startSynth(EmuVoiceState *s)
{
    enterEnvelopeStage(&s->volumeEnvelope, EMU_ENV_DELAY);
    enterEnvelopeStage(&s->modEnvelope, EMU_ENV_DELAY);
    startLfo(&s->modLfo);
    startLfo(&s->vibratoLfo);
    memset(&s->filter, 0, sizeof(s->filter));
    applyModulation(s);
}

static void advanceSynth(EmuVoiceState *s)
{
    advanceEnvelope(&s->volumeEnvelope);
    advanceEnvelope(&s->modEnvelope);
    advanceLfo(&s->modLfo);
    advanceLfo(&s->vibratoLfo);
    if (--s->modulationSamplesLeft == 0)
        applyModulation(s);
    if (s->volumeEnvelope.stage == EMU_ENV_RELEASE && s->volumeEnvelope.level <= ENVELOPE_SILENCE)
    {
        /* The driver stops a voice, and so rewinds it, once its release has faded out. */
        s->playing = false;
        s->position = 0;
    }
}

static void fetchFrame(const EmuVoice *voice, EmuVoiceState *s)
{
    uint32_t frame = s->fetchPosition;

    if (s->looping && frame >= s->loopEnd)
        frame = s->loopStart;
    if (!s->looping && frame >= s->end)
        frame = FRAME_AFTER_END;
    else
        s->fetchPosition = frame + 1;

    memmove(s->tapFrame, s->tapFrame + 1, sizeof(s->tapFrame) - sizeof(s->tapFrame[0]));
    s->tapFrame[EMU_INTERPOLATION_TAPS - 1] = frame;
    for (unsigned int channel = 0; channel < voice->channels; channel++)
    {
        float *tap = s->tap[channel];
        memmove(tap, tap + 1, sizeof(s->tap[0]) - sizeof(tap[0]));
        tap[EMU_INTERPOLATION_TAPS - 1] =
            frame < voice->frameCount
                ? (float)voice->samples[(size_t)frame * voice->channels + channel] / 32768.0f
                : 0.0f;
    }
}

static void updatePosition(EmuVoiceState *s)
{
    if (s->tapFrame[CURRENT_TAP] == FRAME_AFTER_END)
    {
        s->playing = false;
        s->position = s->end;
    }
    else
    {
        s->position = s->tapFrame[CURRENT_TAP];
    }
}

static void updateLooping(EmuVoiceState *s)
{
    /* A voice that is already past its loop end plays on to the end offset. */
    s->looping = s->loopEnabled && s->position < s->loopEnd;
}

static void startVoice(const EmuVoice *voice, EmuVoiceState *s)
{
    if (s->playing)
        return;
    s->playing = true;
    s->fraction = 0;
    s->fetchPosition = s->position;
    updateLooping(s);
    memset(s->tap, 0, sizeof(s->tap));
    for (int i = CURRENT_TAP; i < EMU_INTERPOLATION_TAPS; i++)
        fetchFrame(voice, s);
    if (voice->synth)
        startSynth(s);
    updateGains(voice, s, true);
    updatePosition(s);
}

static void advanceVoice(const EmuVoice *voice, EmuVoiceState *s)
{
    s->fraction += voice->synth ? s->modulatedPitch : s->pitch;
    for (; s->fraction >= FRACTION_ONE; s->fraction -= FRACTION_ONE)
        fetchFrame(voice, s);
    updatePosition(s);
    if (!s->playing)
        return;
    advanceGains(voice, s);
    if (voice->synth)
        advanceSynth(s);
}

static uint32_t *synthRegister(EmuVoiceState *s, EmuRegister reg)
{
    switch (reg)
    {
    case EMU_REG_PITCH:
        return &s->pitch;
    case EMU_REG_ENV_DELAY:
        return &s->volumeEnvelope.delay;
    case EMU_REG_ENV_ATTACK:
        return &s->volumeEnvelope.attack;
    case EMU_REG_ENV_HOLD:
        return &s->volumeEnvelope.hold;
    case EMU_REG_ENV_DECAY:
        return &s->volumeEnvelope.decay;
    case EMU_REG_ENV_SUSTAIN:
        return &s->volumeEnvelope.sustain;
    case EMU_REG_ENV_RELEASE:
        return &s->volumeEnvelope.release;
    case EMU_REG_FILTER_CUTOFF:
        return &s->filterCutoff;
    case EMU_REG_FILTER_Q:
        return &s->filterQ;
    case EMU_REG_MOD_ENV_DELAY:
        return &s->modEnvelope.delay;
    case EMU_REG_MOD_ENV_ATTACK:
        return &s->modEnvelope.attack;
    case EMU_REG_MOD_ENV_HOLD:
        return &s->modEnvelope.hold;
    case EMU_REG_MOD_ENV_DECAY:
        return &s->modEnvelope.decay;
    case EMU_REG_MOD_ENV_SUSTAIN:
        return &s->modEnvelope.sustain;
    case EMU_REG_MOD_ENV_RELEASE:
        return &s->modEnvelope.release;
    case EMU_REG_MOD_LFO_DELAY:
        return &s->modLfo.delay;
    case EMU_REG_MOD_LFO_FREQUENCY:
        return &s->modLfo.frequency;
    case EMU_REG_VIB_LFO_DELAY:
        return &s->vibratoLfo.delay;
    case EMU_REG_VIB_LFO_FREQUENCY:
        return &s->vibratoLfo.frequency;
    default:
        return NULL;
    }
}

static int32_t *depthRegister(EmuModulation *modulation, EmuRegister reg)
{
    switch (reg)
    {
    case EMU_REG_MOD_ENV_TO_PITCH:
        return &modulation->envelopeToPitch;
    case EMU_REG_MOD_ENV_TO_FILTER:
        return &modulation->envelopeToFilter;
    case EMU_REG_MOD_LFO_TO_PITCH:
        return &modulation->lfoToPitch;
    case EMU_REG_MOD_LFO_TO_FILTER:
        return &modulation->lfoToFilter;
    case EMU_REG_MOD_LFO_TO_VOLUME:
        return &modulation->lfoToVolume;
    case EMU_REG_VIB_LFO_TO_PITCH:
        return &modulation->vibratoToPitch;
    default:
        return NULL;
    }
}

static void writeRegister(const EmuVoice *voice, EmuVoiceState *s, const EmuVoiceCommand *command)
{
    uint32_t *reg = synthRegister(s, command->reg);
    int32_t *depth = depthRegister(&s->modulation, command->reg);

    if (reg || depth)
    {
        if (reg)
            *reg = command->value;
        else
            *depth = (int32_t)command->value;
        if (s->playing && voice->synth)
            applyModulation(s);
        return;
    }
    switch (command->reg)
    {
    case EMU_REG_LOOP_START:
        s->loopStart = command->value;
        return;
    case EMU_REG_LOOP_END:
        s->loopEnd = command->value;
        return;
    case EMU_REG_END:
        if (!s->playing)
            s->end = command->value;
        return;
    case EMU_REG_LOOP_STATE:
        s->loopEnabled = command->value != 0;
        if (s->playing)
            updateLooping(s);
        return;
    case EMU_REG_SEND_ROUTE:
        s->route[command->channel][command->send] = command->value;
        return;
    case EMU_REG_ATTENUATION:
        s->attenuation = command->value;
        break;
    case EMU_REG_CHANNEL_VOLUME:
        s->channelVolume[command->channel] = command->value;
        break;
    case EMU_REG_SEND_LEVEL:
        s->sendLevel[command->channel][command->send] = (uint8_t)command->value;
        break;
    default:
        return;
    }
    if (s->playing)
        updateGains(voice, s, false);
}

static void applyCommand(const EmuVoice *voice, EmuVoiceState *s, const EmuVoiceCommand *command)
{
    switch (command->type)
    {
    case COMMAND_PLAY:
        startVoice(voice, s);
        break;
    case COMMAND_STOP:
        s->playing = false;
        s->position = 0;
        break;
    case COMMAND_PAUSE:
        s->playing = false;
        break;
    case COMMAND_RELEASE:
        if (!s->playing)
            break;
        if (!voice->synth)
            s->playing = false;
        else if (s->volumeEnvelope.level <= ENVELOPE_SILENCE)
        {
            s->playing = false;
            s->position = 0;
        }
        else
        {
            enterEnvelopeStage(&s->volumeEnvelope, EMU_ENV_RELEASE);
            enterEnvelopeStage(&s->modEnvelope, EMU_ENV_RELEASE);
        }
        break;
    case COMMAND_SET_POSITION:
    {
        /* The driver pauses and plays again around this, which also restarts the envelope. */
        bool wasPlaying = s->playing;
        s->playing = false;
        s->position = command->value;
        if (wasPlaying)
            startVoice(voice, s);
        break;
    }
    case COMMAND_WRITE:
        writeRegister(voice, s, command);
        break;
    }
}

/* The volume register, which the tremolo also goes through, cannot exceed full scale. */
static float synthGain(const EmuVoiceState *s)
{
    float level = s->volumeEnvelope.level;
    float gain = level * s->tremoloGain;

    if (s->tremoloGain > 1.0f)
        gain = fminf(gain, 1.0f / emuAttenuationToGain(s->attenuation));
    return gain;
}

static void mixSample(
    const EmuVoice *voice, EmuVoiceState *s, float *const buses[EMU_BUS_COUNT], size_t index)
{
    float volume = voice->synth ? synthGain(s) : 1.0f;

    for (unsigned int channel = 0; channel < voice->channels; channel++)
    {
        float sample = interpolate(s->tap[channel], s->fraction);

        if (s->filter.active)
            sample = runFilter(&s->filter, channel, sample);
        sample *= volume;

        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
        {
            uint32_t route = s->route[channel][send];
            if (route < EMU_BUS_COUNT && buses[route])
                buses[route][index] += sample * s->gain[channel][send];
        }
    }
}

/* Runs `s` from `start` to `end`, with `origin` as the first frame of the buses, mixing into the
   buses if there are any, and returns how many commands were applied. Commands at `end` itself are
   left for the caller. */
static size_t runVoice(
    const EmuVoice *voice, EmuVoiceState *s, uint64_t origin, uint64_t start, uint64_t end,
    float *const buses[EMU_BUS_COUNT])
{
    size_t applied = 0;
    uint64_t time = start;

    while (time < end)
    {
        while (applied < voice->commandCount &&
               voice->commands[voice->commandFirst + applied].time <= time)
        {
            applyCommand(voice, s, &voice->commands[voice->commandFirst + applied]);
            applied++;
        }

        uint64_t segmentEnd = end;
        if (applied < voice->commandCount &&
            voice->commands[voice->commandFirst + applied].time < end)
            segmentEnd = voice->commands[voice->commandFirst + applied].time;

        for (; time < segmentEnd && s->playing; time++)
        {
            if (buses)
                mixSample(voice, s, buses, (size_t)(time - origin));
            advanceVoice(voice, s);
        }
        time = segmentEnd;
    }
    return applied;
}

void emuVoiceInit(
    EmuVoice *voice, const int16_t *samples, uint32_t frameCount, unsigned int channels, bool synth)
{
    EmuVoiceState *s = &voice->state;

    buildKernel();
    memset(voice, 0, sizeof(*voice));
    voice->samples = samples;
    voice->frameCount = frameCount;
    voice->channels = channels;
    voice->synth = synth;

    s->pitch = EMU_PITCH_UNITY;
    s->end = frameCount;
    s->loopEnd = frameCount;
    s->volumeEnvelope = (EmuEnvelope){.delay = 0x8000,
                                      .attack = 0x7f,
                                      .hold = 0x7f,
                                      .decay = 0x7f,
                                      .sustain = 0x7f,
                                      .release = 0x7f};
    s->modEnvelope = s->volumeEnvelope;
    s->modEnvelope.linear = true;
    s->modLfo = (EmuLfo){.delay = 0x8000, .frequency = emuCentsToLfoFrequency(0)};
    s->vibratoLfo = s->modLfo;
    s->filterCutoff = 0xff;
    for (unsigned int channel = 0; channel < EMU_VOICE_CHANNELS; channel++)
    {
        s->channelVolume[channel] = 0xffff;
        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
            s->route[channel][send] = EMU_ROUTE_UNUSED;
    }
}

void emuVoiceFree(EmuVoice *voice)
{
    free(voice->commands);
    memset(voice, 0, sizeof(*voice));
}

static bool queueCommand(EmuVoice *voice, EmuVoiceCommand command)
{
    if (voice->commandFirst + voice->commandCount == voice->commandCapacity)
    {
        if (voice->commandFirst > 0)
        {
            memmove(voice->commands, voice->commands + voice->commandFirst,
                    voice->commandCount * sizeof(*voice->commands));
            voice->commandFirst = 0;
        }
        else
        {
            size_t capacity = voice->commandCapacity ? voice->commandCapacity * 2 : 32;
            EmuVoiceCommand *commands =
                realloc(voice->commands, capacity * sizeof(*voice->commands));
            if (!commands)
                return false;
            voice->commands = commands;
            voice->commandCapacity = capacity;
        }
    }
    if (command.time < voice->lastCommandTime)
        command.time = voice->lastCommandTime;
    voice->lastCommandTime = command.time;
    voice->commands[voice->commandFirst + voice->commandCount++] = command;
    return true;
}

bool emuVoicePlay(EmuVoice *voice, uint64_t time)
{
    return queueCommand(voice, (EmuVoiceCommand){.time = time, .type = COMMAND_PLAY});
}

bool emuVoiceStop(EmuVoice *voice, uint64_t time)
{
    return queueCommand(voice, (EmuVoiceCommand){.time = time, .type = COMMAND_STOP});
}

bool emuVoicePause(EmuVoice *voice, uint64_t time)
{
    return queueCommand(voice, (EmuVoiceCommand){.time = time, .type = COMMAND_PAUSE});
}

bool emuVoiceRelease(EmuVoice *voice, uint64_t time)
{
    return queueCommand(voice, (EmuVoiceCommand){.time = time, .type = COMMAND_RELEASE});
}

bool emuVoiceSetPosition(EmuVoice *voice, uint64_t time, uint32_t frame)
{
    return queueCommand(
        voice, (EmuVoiceCommand){.time = time, .type = COMMAND_SET_POSITION, .value = frame});
}

bool emuVoiceWrite(EmuVoice *voice, uint64_t time, EmuRegister reg, uint32_t value)
{
    return queueCommand(
        voice, (EmuVoiceCommand){.time = time, .type = COMMAND_WRITE, .reg = reg, .value = value});
}

bool emuVoiceWriteChannel(EmuVoice *voice, uint64_t time, unsigned int channel, uint32_t volume)
{
    return emuVoiceWriteSend(voice, time, EMU_REG_CHANNEL_VOLUME, channel, 0, volume);
}

bool emuVoiceWriteSend(
    EmuVoice *voice, uint64_t time, EmuRegister reg, unsigned int channel, unsigned int send,
    uint32_t value)
{
    if (channel >= EMU_VOICE_CHANNELS || send >= EMU_VOICE_SENDS)
        return false;
    return queueCommand(
        voice, (EmuVoiceCommand){.time = time,
                                 .type = COMMAND_WRITE,
                                 .reg = reg,
                                 .channel = (uint8_t)channel,
                                 .send = (uint8_t)send,
                                 .value = value});
}

void emuVoiceRender(
    EmuVoice *voice, uint64_t origin, uint64_t end, float *const buses[EMU_BUS_COUNT])
{
    if (end <= voice->rendered)
        return;

    size_t applied = runVoice(voice, &voice->state, origin, voice->rendered, end, buses);

    voice->rendered = end;
    voice->commandFirst += applied;
    voice->commandCount -= applied;
    if (voice->commandCount == 0)
        voice->commandFirst = 0;
}

EmuVoiceStatus emuVoiceStatusAt(const EmuVoice *voice, uint64_t time)
{
    EmuVoiceState s = voice->state;

    /* A caller must see the effect of its own earlier calls. */
    if (voice->commandCount > 0 && time < voice->lastCommandTime)
        time = voice->lastCommandTime;
    if (time < voice->rendered)
        time = voice->rendered;

    size_t applied = runVoice(voice, &s, 0, voice->rendered, time, NULL);
    for (; applied < voice->commandCount; applied++)
        applyCommand(voice, &s, &voice->commands[voice->commandFirst + applied]);
    return (EmuVoiceStatus){.playing = s.playing, .position = s.position};
}
