#include "../libsegaapi.h"

#include "../../log/log.h"
#include "emu_clock.h"
#include "emu_mixer.h"
#include "emu_reverb.h"
#include "emu_units.h"
#include "segaapi_chorus.h"
#include "segaapi_driver_files.h"
#include "segaapi_output.h"
#include "segaapi_reverb.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* API behaviour follows libsegaapi.so and ha10kx.ko 2.07. */

#define RENDER_FRAMES 480
#define SYNTH_PARAM_COUNT (MOD_ENV_TO_FILTER_CUTOFF + 1)
#define IO_COUNT (IN_LINEIN_RIGHT + 1)

#define EAX_DEFERRED 0x80000000ul
#define EAX_REVERB_ENVIRONMENT 0x00000002ul
#define EAX_CHORUS_ALL 0x00000001ul
#define EAX_CHORUS_WAVEFORM 0x00000002ul
#define EAX_CHORUS_PHASE 0x00000003ul
#define EAX_CHORUS_RATE 0x00000004ul
#define EAX_CHORUS_DEPTH 0x00000005ul
#define EAX_CHORUS_FEEDBACK 0x00000006ul
#define EAX_CHORUS_DELAY 0x00000007ul
#define EAX_FXSLOT_LOADEFFECT 0x00010002ul
#define EAX_FXSLOT_VOLUME 0x00010003ul

typedef struct SegaBuffer
{
    struct SegaBuffer *next;
    EmuVoice voice;
    int16_t *samples;
    bool ownsSamples;
    unsigned int size;
    OutputFormat format;
    bool synth;
    PlaybackStatus status;
    unsigned int priority;
    void *userData;
    uint32_t loopStart; /* frames, as are the next three */
    uint32_t loopEnd;
    uint32_t end;
    uint32_t position; /* set for the next start */
    bool positionSet;
    bool looping;
    int basePitch; /* cents */
    int synthParams[SYNTH_PARAM_COUNT];
    unsigned int channelVolume[EMU_VOICE_CHANNELS];
    Routing route[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];
    unsigned int sendLevel[EMU_VOICE_CHANNELS][EMU_VOICE_SENDS];
} SegaBuffer;

/* Held for every use of the state below; the audio thread takes it once per block. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool initialized;
static SegaBuffer *buffers;
static EmuMixer mixer;
static EmuClock mixerClock;
static float busData[EMU_BUS_COUNT][RENDER_FRAMES];
static int lastStatus;
static unsigned int fxReturnRouting[2];
static unsigned int ioVolumes[IO_COUNT];
static SPDIFOutputSampleRate spdifSampleRate;
static unsigned int spdifStatus[2];
static Routing spdifRouting[2];

static void render(float *interleaved, size_t frames, double seconds)
{
    float *buses[EMU_BUS_COUNT];

    for (unsigned int bus = 0; bus < EMU_BUS_COUNT; bus++)
        buses[bus] = busData[bus];
    pthread_mutex_lock(&lock);
    for (size_t done = 0; done < frames;)
    {
        size_t count = frames - done < RENDER_FRAMES ? frames - done : RENDER_FRAMES;
        emuMixerRenderBuses(&mixer, buses, count);
        segaapiReverbProcess(buses, count);
        segaapiChorusProcess(buses, count);
        emuMixerWriteOutput(&mixer, buses, interleaved + done * EMU_OUTPUT_CHANNELS, count);
        done += count;
    }
    emuClockBlock(&mixerClock, seconds, mixer.time, frames);
    pthread_mutex_unlock(&lock);
}

/* Brings the voice up to the present, so that commands and position reads take effect here. */
static uint64_t advance(SegaBuffer *buffer)
{
    emuMixerAdvanceVoice(&mixer, &buffer->voice, emuClockNow(&mixerClock, segaapiOutputSeconds()));
    return buffer->voice.rendered;
}

static int finish(int status)
{
    lastStatus = status;
    pthread_mutex_unlock(&lock);
    return status;
}

/* Returns with the lock held. */
static SegaBuffer *lockBuffer(void *handle)
{
    pthread_mutex_lock(&lock);
    for (SegaBuffer *buffer = buffers; buffer; buffer = buffer->next)
        if (buffer == handle)
            return buffer;
    return NULL;
}

/* Like lockBuffer, but sets the status and releases the lock if there is no such buffer. */
static SegaBuffer *lockBufferOrFail(void *handle)
{
    SegaBuffer *buffer = lockBuffer(handle);

    if (!buffer)
        finish(SEGA_ERROR_BAD_HANDLE);
    return buffer;
}

static int checkSynth(const SegaBuffer *buffer)
{
    if (buffer->format.byNumChans != 1)
        return SEGA_ERROR_INVALID_CHANNEL;
    return buffer->synth ? SEGA_SUCCESS : SEGA_ERROR_FAIL;
}

static int checkFormat(const OutputFormat *format)
{
    if ((format->dwSampleFormat & SIGNED_16PCM) == 0)
        return SEGA_ERROR_BAD_CONFIG;
    if (format->dwSampleRate < 8000 || format->dwSampleRate > 48000)
        return SEGA_ERROR_BAD_SAMPLERATE;
    if (format->byNumChans == 0 || format->byNumChans > EMU_VOICE_CHANNELS)
        return SEGA_ERROR_INVALID_CHANNEL;
    return SEGA_SUCCESS;
}

static bool validRoute(Routing route)
{
    return route == UNUSED_PORT || (unsigned int)route <= REAR_RIGHT_PORT ||
           (route >= FXSLOT0_PORT && route <= FXSLOT3_PORT);
}

static unsigned int frameBytes(const SegaBuffer *buffer)
{
    return buffer->format.byNumChans * sizeof(int16_t);
}

static void warnSilentRoute(Routing route)
{
    static bool warned;

    /* The board has a chorus in slot 1; nothing is connected to slots 2 and 3. */
    if (route != FXSLOT1_PORT || warned || segaapiChorusAvailable())
        return;
    warned = true;
    log_warn(plfSegaapi, "The game uses the chorus, which needs sblfx.ko in " SEGAAPI_DRIVER_DIR);
}

static void writeRoute(
    SegaBuffer *buffer, uint64_t time, unsigned int channel, unsigned int send, Routing route)
{
    buffer->route[channel][send] = route;
    emuVoiceWriteSend(&buffer->voice, time, EMU_REG_SEND_ROUTE, channel, send,
                      route == UNUSED_PORT ? EMU_ROUTE_UNUSED : (uint32_t)route);
}

static void writeSendLevel(
    SegaBuffer *buffer, uint64_t time, unsigned int channel, unsigned int send, unsigned int level)
{
    buffer->sendLevel[channel][send] = level;
    emuVoiceWriteSend(
        &buffer->voice, time, EMU_REG_SEND_LEVEL, channel, send, emuSendLevelToRegister(level));
    if (level != 0)
        warnSilentRoute(buffer->route[channel][send]);
}

static void writeSampleRate(SegaBuffer *buffer, uint64_t time, unsigned int sampleRate)
{
    uint32_t pitch = emuSampleRateToLinearPitch(sampleRate);

    buffer->format.dwSampleRate = sampleRate;
    if (buffer->synth)
    {
        uint32_t logPitch = emuSampleRateToLogPitch(sampleRate);
        buffer->basePitch = emuLogPitchToCents(logPitch);
        pitch = emuLogPitchToLinearPitch(logPitch);
    }
    emuVoiceWrite(&buffer->voice, time, EMU_REG_PITCH, pitch);
}

static void writeDepth(EmuVoice *voice, uint64_t time, EmuRegister reg, int32_t depth)
{
    emuVoiceWrite(voice, time, reg, (uint32_t)depth);
}

/* `value` is in the driver's units, so the pitch includes the base pitch. */
static void writeSynthParam(SegaBuffer *buffer, uint64_t time, SynthParams param, int value)
{
    EmuVoice *voice = &buffer->voice;

    buffer->synthParams[param] = value;
    switch (param)
    {
    case ATTENUATION:
        emuVoiceWrite(voice, time, EMU_REG_ATTENUATION, emuCentibelsToAttenuation(value));
        break;
    case PITCH:
        emuVoiceWrite(
            voice, time, EMU_REG_PITCH, emuLogPitchToLinearPitch(emuCentsToLogPitch(value)));
        break;
    case DELAY_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_DELAY, emuTimeCentsToDelay(value));
        break;
    case ATTACK_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_ATTACK, emuTimeCentsToAttack(value));
        break;
    case HOLD_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_HOLD, emuTimeCentsToHold(value));
        break;
    case DECAY_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_DECAY, emuTimeCentsToDecayRelease(value));
        break;
    case SUSTAIN_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_SUSTAIN, emuPermilleToSustain(value));
        break;
    case RELEASE_VOL_ENV:
        emuVoiceWrite(voice, time, EMU_REG_ENV_RELEASE, emuTimeCentsToDecayRelease(value));
        break;
    case FILTER_CUTOFF:
        emuVoiceWrite(voice, time, EMU_REG_FILTER_CUTOFF, emuCentsToFilterCutoff(value));
        break;
    case FILTER_Q:
        emuVoiceWrite(voice, time, EMU_REG_FILTER_Q, emuCentibelsToFilterQ(value));
        break;
    case DELAY_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_DELAY, emuTimeCentsToDelay(value));
        break;
    case ATTACK_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_ATTACK, emuTimeCentsToAttack(value));
        break;
    case HOLD_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_HOLD, emuTimeCentsToHold(value));
        break;
    case DECAY_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_DECAY, emuTimeCentsToDecayRelease(value));
        break;
    case SUSTAIN_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_SUSTAIN, emuPermilleToSustain(value));
        break;
    case RELEASE_MOD_ENV:
        emuVoiceWrite(voice, time, EMU_REG_MOD_ENV_RELEASE, emuTimeCentsToDecayRelease(value));
        break;
    case DELAY_MOD_LFO:
        emuVoiceWrite(voice, time, EMU_REG_MOD_LFO_DELAY, emuTimeCentsToDelay(value));
        break;
    case FREQ_MOD_LFO:
        emuVoiceWrite(voice, time, EMU_REG_MOD_LFO_FREQUENCY, emuCentsToLfoFrequency(value));
        break;
    case DELAY_VIB_LFO:
        emuVoiceWrite(voice, time, EMU_REG_VIB_LFO_DELAY, emuTimeCentsToDelay(value));
        break;
    case FREQ_VIB_LFO:
        emuVoiceWrite(voice, time, EMU_REG_VIB_LFO_FREQUENCY, emuCentsToLfoFrequency(value));
        break;
    case MOD_LFO_TO_PITCH:
        writeDepth(voice, time, EMU_REG_MOD_LFO_TO_PITCH, emuCentsToPitchModulation(value));
        break;
    case VIB_LFO_TO_PITCH:
        writeDepth(voice, time, EMU_REG_VIB_LFO_TO_PITCH, emuCentsToPitchModulation(value));
        break;
    case MOD_LFO_TO_FILTER_CUTOFF:
        writeDepth(voice, time, EMU_REG_MOD_LFO_TO_FILTER, emuCentsToLfoFilterModulation(value));
        break;
    case MOD_LFO_TO_ATTENUATION:
        writeDepth(
            voice, time, EMU_REG_MOD_LFO_TO_VOLUME, emuCentibelsToLfoAttenuationModulation(value));
        break;
    case MOD_ENV_TO_PITCH:
        writeDepth(voice, time, EMU_REG_MOD_ENV_TO_PITCH, emuCentsToPitchModulation(value));
        break;
    case MOD_ENV_TO_FILTER_CUTOFF:
        writeDepth(
            voice, time, EMU_REG_MOD_ENV_TO_FILTER, emuCentsToEnvelopeFilterModulation(value));
        break;
    }
}

static void initSynthParams(SegaBuffer *buffer)
{
    static const int defaults[SYNTH_PARAM_COUNT] = {
        [FILTER_CUTOFF] = 13500,
        [DELAY_VOL_ENV] = -12000, [ATTACK_VOL_ENV] = -12000, [HOLD_VOL_ENV] = -12000,
        [DECAY_VOL_ENV] = -12000, [RELEASE_VOL_ENV] = -12000,
        [DELAY_MOD_ENV] = -12000, [ATTACK_MOD_ENV] = -12000, [HOLD_MOD_ENV] = -12000,
        [DECAY_MOD_ENV] = -12000, [RELEASE_MOD_ENV] = -12000,
        [DELAY_MOD_LFO] = -12000, [DELAY_VIB_LFO] = -12000,
    };

    memcpy(buffer->synthParams, defaults, sizeof(defaults));
    buffer->synthParams[PITCH] = buffer->basePitch;
}

/* Starts over with the current format; the send settings stay. */
static bool createVoice(SegaBuffer *buffer)
{
    uint32_t frames = buffer->size / frameBytes(buffer);
    uint64_t time;

    emuVoiceInit(&buffer->voice, buffer->samples, frames, buffer->format.byNumChans, buffer->synth);
    if (!emuMixerAddVoice(&mixer, &buffer->voice))
        return false;
    buffer->loopStart = 0;
    buffer->loopEnd = frames;
    buffer->end = frames;
    time = advance(buffer);
    writeSampleRate(buffer, time, buffer->format.dwSampleRate);
    if (buffer->synth)
        initSynthParams(buffer);
    for (unsigned int channel = 0; channel < buffer->format.byNumChans; channel++)
    {
        buffer->channelVolume[channel] = VOL_MAX;
        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
        {
            writeRoute(buffer, time, channel, send, buffer->route[channel][send]);
            writeSendLevel(buffer, time, channel, send, buffer->sendLevel[channel][send]);
        }
    }
    return true;
}

static void destroyVoice(SegaBuffer *buffer)
{
    advance(buffer);
    emuMixerRemoveVoice(&mixer, &buffer->voice);
    emuVoiceFree(&buffer->voice);
}

static void freeBuffer(SegaBuffer *buffer)
{
    if (buffer->ownsSamples)
        free(buffer->samples);
    free(buffer);
}

static void removeBuffer(SegaBuffer *buffer)
{
    SegaBuffer **link = &buffers;

    while (*link != buffer)
        link = &(*link)->next;
    *link = buffer->next;
    destroyVoice(buffer);
    freeBuffer(buffer);
}

static void removeAllBuffers(void)
{
    while (buffers)
        removeBuffer(buffers);
}

static bool isPlaying(SegaBuffer *buffer, uint64_t time)
{
    return emuVoiceStatusAt(&buffer->voice, time).playing;
}

static void start(SegaBuffer *buffer, uint64_t time)
{
    EmuVoice *voice = &buffer->voice;

    buffer->status = PLAYBACK_STATUS_ACTIVE;
    if (isPlaying(buffer, time))
    {
        buffer->positionSet = false;
        return;
    }
    if (buffer->positionSet)
        emuVoiceSetPosition(voice, time, buffer->position);
    buffer->positionSet = false;
    emuVoiceWrite(voice, time, EMU_REG_LOOP_START, buffer->loopStart);
    emuVoiceWrite(voice, time, EMU_REG_LOOP_END, buffer->loopEnd);
    emuVoiceWrite(voice, time, EMU_REG_LOOP_STATE, buffer->looping);
    emuVoiceWrite(voice, time, EMU_REG_END, buffer->end);
    emuVoicePlay(voice, time);
}

int SEGAAPI_Play(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    start(buffer, advance(buffer));
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_Pause(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    emuVoicePause(&buffer->voice, advance(buffer));
    buffer->status = PLAYBACK_STATUS_PAUSE;
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_Stop(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    emuVoiceStop(&buffer->voice, advance(buffer));
    buffer->positionSet = false;
    buffer->status = PLAYBACK_STATUS_STOP;
    return finish(SEGA_SUCCESS);
}

static bool validSetup(
    const SegaBuffer *buffer, unsigned int routeCount, const SendRouteParamSet *routes,
    unsigned int levelCount, const SendLevelParamSet *levels, unsigned int synthCount,
    const SynthParamSet *synthParams)
{
    for (unsigned int i = 0; i < routeCount; i++)
        if (routes[i].dwChannel >= buffer->format.byNumChans || routes[i].dwSend >= EMU_VOICE_SENDS ||
            !validRoute(routes[i].dwDest))
            return false;
    for (unsigned int i = 0; i < levelCount; i++)
        if (levels[i].dwChannel >= buffer->format.byNumChans || levels[i].dwSend >= EMU_VOICE_SENDS)
            return false;
    for (unsigned int i = 0; i < synthCount; i++)
        if ((unsigned int)synthParams[i].param >= SYNTH_PARAM_COUNT)
            return false;
    return true;
}

static void applyVoiceParams(SegaBuffer *buffer, unsigned int count, const VoiceParamSet *params)
{
    for (unsigned int i = 0; i < count; i++)
    {
        uint32_t frame = params[i].dwParam1 / frameBytes(buffer);
        switch (params[i].VoiceIoctl)
        {
        case SET_START_LOOP_OFFSET:
            buffer->loopStart = frame;
            break;
        case SET_END_LOOP_OFFSET:
            buffer->loopEnd = frame;
            break;
        case SET_END_OFFSET:
            buffer->end = frame;
            break;
        case SET_PLAY_POSITION:
            buffer->position = frame;
            buffer->positionSet = true;
            break;
        case SET_LOOP_STATE:
            buffer->looping = params[i].dwParam1 != 0;
            break;
        case SET_NOTIFICATION_POINT:
        case CLEAR_NOTIFICATION_POINT:
        case SET_NOTIFICATION_FREQUENCY:
            break;
        }
    }
}

/* The original adds the base pitch in the caller's own array, and so does this. */
static void addBasePitch(const SegaBuffer *buffer, unsigned int count, SynthParamSet *params)
{
    for (unsigned int i = 0; i < count; i++)
        if (params[i].param == PITCH)
            params[i].lPARWValue += buffer->basePitch;
}

int SEGAAPI_PlayWithSetup(
    void *hHandle, unsigned int dwNumSendRouteParams, SendRouteParamSet *pSendRouteParams,
    unsigned int dwNumSendLevelParams, SendLevelParamSet *pSendLevelParams,
    unsigned int dwNumVoiceParams, VoiceParamSet *pVoiceParams, unsigned int dwNumSynthParams,
    SynthParamSet *pSynthParams)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int status;
    uint64_t time;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    status = checkSynth(buffer);
    if (status != SEGA_SUCCESS)
        return finish(status);
    if (!validSetup(buffer, dwNumSendRouteParams, pSendRouteParams, dwNumSendLevelParams,
                    pSendLevelParams, dwNumSynthParams, pSynthParams))
        return finish(SEGA_ERROR_BAD_PARAM);

    time = advance(buffer);
    addBasePitch(buffer, dwNumSynthParams, pSynthParams);
    applyVoiceParams(buffer, dwNumVoiceParams, pVoiceParams);
    for (unsigned int i = 0; i < dwNumSynthParams; i++)
        writeSynthParam(buffer, time, pSynthParams[i].param, pSynthParams[i].lPARWValue);
    for (unsigned int i = 0; i < dwNumSendRouteParams; i++)
        writeRoute(buffer, time, pSendRouteParams[i].dwChannel, pSendRouteParams[i].dwSend,
                   pSendRouteParams[i].dwDest);
    for (unsigned int i = 0; i < dwNumSendLevelParams; i++)
        writeSendLevel(buffer, time, pSendLevelParams[i].dwChannel, pSendLevelParams[i].dwSend,
                       pSendLevelParams[i].dwLevel);
    start(buffer, time);
    return finish(SEGA_SUCCESS);
}

PlaybackStatus SEGAAPI_GetPlaybackStatus(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    PlaybackStatus status;

    if (!buffer)
        return PLAYBACK_STATUS_INVALID;
    if (buffer->status == PLAYBACK_STATUS_ACTIVE && !isPlaying(buffer, advance(buffer)))
        buffer->status = PLAYBACK_STATUS_STOP;
    status = buffer->status;
    pthread_mutex_unlock(&lock);
    return status;
}

int SEGAAPI_SetFormat(void *hHandle, OutputFormat *pFormat)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int status;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    if (!pFormat)
        return finish(SEGA_ERROR_BAD_POINTER);
    status = checkFormat(pFormat);
    if (status != SEGA_SUCCESS)
        return finish(status);
    if (buffer->status != PLAYBACK_STATUS_STOP)
        return finish(SEGA_ERROR_PLAYING);
    /* The driver cannot add the second voice that stereo needs. */
    if (pFormat->byNumChans > buffer->format.byNumChans)
        return finish(SEGA_ERROR_FAIL);
    destroyVoice(buffer);
    buffer->format = *pFormat;
    buffer->positionSet = false;
    /* Cannot fail: removing the voice has just made room for it. */
    createVoice(buffer);
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_GetFormat(void *hHandle, OutputFormat *pFormat)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    if (!pFormat)
        return finish(SEGA_ERROR_BAD_POINTER);
    *pFormat = buffer->format;
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetSampleRate(void *hHandle, unsigned int dwSampleRate)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    if (dwSampleRate < 8000 || dwSampleRate > 48000)
        return finish(SEGA_ERROR_BAD_SAMPLERATE);
    writeSampleRate(buffer, advance(buffer), dwSampleRate);
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetSampleRate(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    unsigned int sampleRate;

    if (!buffer)
        return 0;
    sampleRate = buffer->format.dwSampleRate;
    pthread_mutex_unlock(&lock);
    return sampleRate;
}

int SEGAAPI_SetPriority(void *hHandle, unsigned int dwPriority)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    buffer->priority = dwPriority;
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetPriority(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    unsigned int priority;

    if (!buffer)
        return 0;
    priority = buffer->priority;
    pthread_mutex_unlock(&lock);
    return priority;
}

int SEGAAPI_SetUserData(void *hHandle, void *hUserData)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    buffer->userData = hUserData;
    return finish(SEGA_SUCCESS);
}

void *SEGAAPI_GetUserData(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    void *userData;

    if (!buffer)
        return NULL;
    userData = buffer->userData;
    pthread_mutex_unlock(&lock);
    return userData;
}

/* Like lockBufferOrFail, after the checks that every send function makes. */
static SegaBuffer *lockSendOrFail(void *handle, unsigned int channel, unsigned int send, int *status)
{
    SegaBuffer *buffer = lockBuffer(handle);

    *status = SEGA_SUCCESS;
    if (send >= EMU_VOICE_SENDS)
        *status = SEGA_ERROR_INVALID_SEND;
    else if (!buffer)
        *status = SEGA_ERROR_BAD_HANDLE;
    else if (channel >= buffer->format.byNumChans)
        *status = SEGA_ERROR_INVALID_CHANNEL;
    if (*status == SEGA_SUCCESS)
        return buffer;
    finish(*status);
    return NULL;
}

int SEGAAPI_SetSendRouting(void *hHandle, unsigned int dwChannel, unsigned int dwSend, Routing dwDest)
{
    SegaBuffer *buffer;
    int status;

    if (!validRoute(dwDest))
    {
        SEGAAPI_SetLastStatus(SEGA_ERROR_BAD_PARAM);
        return SEGA_ERROR_BAD_PARAM;
    }
    buffer = lockSendOrFail(hHandle, dwChannel, dwSend, &status);
    if (!buffer)
        return status;
    writeRoute(buffer, advance(buffer), dwChannel, dwSend, dwDest);
    return finish(SEGA_SUCCESS);
}

Routing SEGAAPI_GetSendRouting(void *hHandle, unsigned int dwChannel, unsigned int dwSend)
{
    int status;
    SegaBuffer *buffer = lockSendOrFail(hHandle, dwChannel, dwSend, &status);
    Routing route;

    if (!buffer)
        return UNUSED_PORT;
    route = buffer->route[dwChannel][dwSend];
    finish(SEGA_SUCCESS);
    return route;
}

int SEGAAPI_SetSendLevel(void *hHandle, unsigned int dwChannel, unsigned int dwSend, unsigned int dwLevel)
{
    int status;
    SegaBuffer *buffer = lockSendOrFail(hHandle, dwChannel, dwSend, &status);

    if (!buffer)
        return status;
    writeSendLevel(buffer, advance(buffer), dwChannel, dwSend, dwLevel);
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetSendLevel(void *hHandle, unsigned int dwChannel, unsigned int dwSend)
{
    int status;
    SegaBuffer *buffer = lockSendOrFail(hHandle, dwChannel, dwSend, &status);
    unsigned int level;

    if (!buffer)
        return 0;
    level = buffer->sendLevel[dwChannel][dwSend];
    finish(SEGA_SUCCESS);
    return level;
}

int SEGAAPI_SetChannelVolume(void *hHandle, unsigned int dwChannel, unsigned int dwVolume)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    uint64_t time;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    if (dwChannel >= buffer->format.byNumChans)
        return finish(SEGA_ERROR_INVALID_CHANNEL);
    time = advance(buffer);
    if (buffer->synth)
        emuVoiceWrite(&buffer->voice, time, EMU_REG_ATTENUATION, 0xff - (dwVolume >> 24));
    emuVoiceWriteChannel(&buffer->voice, time, dwChannel, dwVolume >> 16);
    buffer->channelVolume[dwChannel] = dwVolume;
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetChannelVolume(void *hHandle, unsigned int dwChannel)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    unsigned int channelVolume;

    if (!buffer)
        return 0;
    if (dwChannel >= buffer->format.byNumChans)
    {
        finish(SEGA_ERROR_INVALID_CHANNEL);
        return 0;
    }
    channelVolume = buffer->channelVolume[dwChannel];
    finish(SEGA_SUCCESS);
    return channelVolume;
}

int SEGAAPI_SetPlaybackPosition(void *hHandle, unsigned int dwPlaybackPos)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    emuVoiceSetPosition(&buffer->voice, advance(buffer), dwPlaybackPos / frameBytes(buffer));
    buffer->positionSet = false;
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetPlaybackPosition(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    unsigned int position;

    if (!buffer)
        return 0;
    position = emuVoiceStatusAt(&buffer->voice, advance(buffer)).position * frameBytes(buffer);
    pthread_mutex_unlock(&lock);
    return position;
}

/* Notifications never reach the game on the board: the original only installs its own empty
   callback. */
static int acceptNotification(void *handle)
{
    return lockBufferOrFail(handle) ? finish(SEGA_SUCCESS) : SEGA_ERROR_BAD_HANDLE;
}

int SEGAAPI_SetNotificationFrequency(void *hHandle, unsigned int dwFrameCount)
{
    (void)dwFrameCount;
    return acceptNotification(hHandle);
}

int SEGAAPI_SetNotificationPoint(void *hHandle, unsigned int dwBufferOffset)
{
    (void)dwBufferOffset;
    return acceptNotification(hHandle);
}

int SEGAAPI_ClearNotificationPoint(void *hHandle, unsigned int dwBufferOffset)
{
    (void)dwBufferOffset;
    return acceptNotification(hHandle);
}

int SEGAAPI_SetStartLoopOffset(void *hHandle, unsigned int dwOffset)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    buffer->loopStart = dwOffset / frameBytes(buffer);
    emuVoiceWrite(&buffer->voice, advance(buffer), EMU_REG_LOOP_START, buffer->loopStart);
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetEndLoopOffset(void *hHandle, unsigned int dwOffset)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    buffer->loopEnd = dwOffset / frameBytes(buffer);
    emuVoiceWrite(&buffer->voice, advance(buffer), EMU_REG_LOOP_END, buffer->loopEnd);
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetEndOffset(void *hHandle, unsigned int dwOffset)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    if (!isPlaying(buffer, advance(buffer)))
        buffer->end = dwOffset / frameBytes(buffer);
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetLoopState(void *hHandle, int bDoContinuousLooping)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    buffer->looping = bDoContinuousLooping != 0;
    emuVoiceWrite(&buffer->voice, advance(buffer), EMU_REG_LOOP_STATE, buffer->looping);
    return finish(SEGA_SUCCESS);
}

typedef enum
{
    OFFSET_LOOP_START,
    OFFSET_LOOP_END,
    OFFSET_END
} OffsetKind;

static unsigned int getOffset(void *handle, OffsetKind kind)
{
    SegaBuffer *buffer = lockBufferOrFail(handle);
    uint32_t frame;

    if (!buffer)
        return 0;
    frame = kind == OFFSET_LOOP_START ? buffer->loopStart
            : kind == OFFSET_LOOP_END ? buffer->loopEnd
                                      : buffer->end;
    frame *= frameBytes(buffer);
    pthread_mutex_unlock(&lock);
    return frame;
}

unsigned int SEGAAPI_GetStartLoopOffset(void *hHandle)
{
    return getOffset(hHandle, OFFSET_LOOP_START);
}

unsigned int SEGAAPI_GetEndLoopOffset(void *hHandle)
{
    return getOffset(hHandle, OFFSET_LOOP_END);
}

unsigned int SEGAAPI_GetEndOffset(void *hHandle)
{
    return getOffset(hHandle, OFFSET_END);
}

int SEGAAPI_GetLoopState(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int looping;

    if (!buffer)
        return 0;
    looping = buffer->looping;
    pthread_mutex_unlock(&lock);
    return looping;
}

/* The voice reads the game's memory itself, so there is nothing to update. */
int SEGAAPI_UpdateBuffer(void *hHandle, unsigned int dwStartOffset, unsigned int dwLength)
{
    (void)dwStartOffset;
    (void)dwLength;
    return lockBufferOrFail(hHandle) ? finish(SEGA_SUCCESS) : SEGA_ERROR_BAD_HANDLE;
}

int SEGAAPI_SetSynthParam(void *hHandle, SynthParams param, int lPARWValue)
{
    SynthParamSet set = {param, lPARWValue};
    return SEGAAPI_SetSynthParamMultiple(hHandle, 1, &set);
}

int SEGAAPI_SetSynthParamMultiple(void *hHandle, unsigned int dwNumParams, SynthParamSet *pSynthParams)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int status;
    uint64_t time;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    status = checkSynth(buffer);
    if (status != SEGA_SUCCESS)
        return finish(status);
    if (!validSetup(buffer, 0, NULL, 0, NULL, dwNumParams, pSynthParams))
        return finish(SEGA_ERROR_BAD_PARAM);
    time = advance(buffer);
    addBasePitch(buffer, dwNumParams, pSynthParams);
    for (unsigned int i = 0; i < dwNumParams; i++)
        writeSynthParam(buffer, time, pSynthParams[i].param, pSynthParams[i].lPARWValue);
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_GetSynthParam(void *hHandle, SynthParams param)
{
    SynthParamSet set = {param, -1};
    return SEGAAPI_GetSynthParamMultiple(hHandle, 1, &set) == SEGA_SUCCESS ? set.lPARWValue : -1;
}

int SEGAAPI_GetSynthParamMultiple(void *hHandle, unsigned int dwNumParams, SynthParamSet *pSynthParams)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int status;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    status = checkSynth(buffer);
    if (status != SEGA_SUCCESS)
        return finish(status);
    if (!validSetup(buffer, 0, NULL, 0, NULL, dwNumParams, pSynthParams))
        return finish(SEGA_ERROR_BAD_PARAM);
    for (unsigned int i = 0; i < dwNumParams; i++)
    {
        pSynthParams[i].lPARWValue = buffer->synthParams[pSynthParams[i].param];
        if (pSynthParams[i].param == PITCH)
            pSynthParams[i].lPARWValue -= buffer->basePitch;
    }
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetReleaseState(void *hHandle, int bSet)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    int status;

    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    status = checkSynth(buffer);
    if (status == SEGA_SUCCESS && bSet == 1)
        emuVoiceRelease(&buffer->voice, advance(buffer));
    return finish(status);
}

static void setDefaultSends(SegaBuffer *buffer)
{
    for (unsigned int channel = 0; channel < EMU_VOICE_CHANNELS; channel++)
        for (unsigned int send = 0; send < EMU_VOICE_SENDS; send++)
            buffer->route[channel][send] = UNUSED_PORT;
    buffer->route[0][0] = FRONT_LEFT_PORT;
    if (buffer->format.byNumChans == 1)
        buffer->route[0][1] = FRONT_RIGHT_PORT;
    else
        buffer->route[1][0] = FRONT_RIGHT_PORT;
}

static int checkConfig(const BufferConfig *config, unsigned int flags, const OutputFormat *format)
{
    int status = checkFormat(format);

    if (status != SEGA_SUCCESS)
        return status;
    if (config->mapData.dwSize < config->mapData.dwOffset)
        return SEGA_ERROR_BAD_CONFIG;
    if ((flags & SYNTH_BUFFER) && format->byNumChans != 1)
        return SEGA_ERROR_BAD_PARAM;
    if ((flags & ALLOC_USER_MEM) && (flags & USE_MAPPED_MEM))
        return SEGA_ERROR_BAD_PARAM;
    return SEGA_SUCCESS;
}

static SegaBuffer *createBuffer(
    const BufferConfig *config, unsigned int flags, const OutputFormat *format)
{
    SegaBuffer *buffer = calloc(1, sizeof(*buffer));
    if (!buffer)
        return NULL;
    buffer->format = *format;
    buffer->synth = (flags & SYNTH_BUFFER) != 0;
    buffer->size = config->mapData.dwSize;
    buffer->priority = config->dwPriority;
    buffer->userData = config->hUserData;
    buffer->ownsSamples = (flags & (ALLOC_USER_MEM | USE_MAPPED_MEM)) == 0;
    buffer->samples = buffer->ownsSamples ? calloc(1, buffer->size) : config->mapData.hBufferHdr;
    setDefaultSends(buffer);
    if (buffer->samples && createVoice(buffer))
        return buffer;
    freeBuffer(buffer);
    return NULL;
}

int SEGAAPI_CreateBuffer(
    BufferConfig *pConfig, BufferCallback pCallback, unsigned int dwFlags, void **phHandle)
{
    SegaBuffer *buffer;
    OutputFormat format;
    int status;

    (void)pCallback;
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    if (!pConfig || !phHandle)
        return finish(SEGA_ERROR_BAD_POINTER);
    format = (OutputFormat){pConfig->dwSampleRate, pConfig->dwSampleFormat, pConfig->byNumChans};
    status = checkConfig(pConfig, dwFlags, &format);
    if (status != SEGA_SUCCESS)
        return finish(status);
    buffer = createBuffer(pConfig, dwFlags, &format);
    if (!buffer)
        return finish(SEGA_ERROR_NO_RESOURCES);
    buffer->next = buffers;
    buffers = buffer;
    pConfig->mapData.dwOffset = 0;
    pConfig->mapData.hBufferHdr = buffer->samples;
    *phHandle = buffer;
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_DestroyBuffer(void *hHandle)
{
    SegaBuffer *buffer = lockBufferOrFail(hHandle);
    if (!buffer)
        return SEGA_ERROR_BAD_HANDLE;
    removeBuffer(buffer);
    return finish(SEGA_SUCCESS);
}

static bool sameGuid(const GUID *a, const GUID *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

/* Where the outputs of slots 2 and 3 return to; nothing is connected to those slots. */
static int accessFxReturn(unsigned long property, unsigned int *data, unsigned long size, bool set)
{
    if (property > 1 || !data || size < sizeof(*data) || (set && *data > 1))
        return SEGA_ERROR_BAD_PARAM;
    if (set)
        fxReturnRouting[property] = *data;
    else
        *data = fxReturnRouting[property];
    return SEGA_SUCCESS;
}

static bool setSlot(
    unsigned long property, const void *data, unsigned long size, const GUID *effect,
    void (*setEnabled)(bool enabled), void (*setVolume)(int millibels))
{
    switch (property)
    {
    case EAX_FXSLOT_VOLUME:
        if (size < sizeof(int))
            return false;
        setVolume(*(const int *)data);
        return true;
    case EAX_FXSLOT_LOADEFFECT:
        if (size < sizeof(GUID) || (!sameGuid(data, effect) && !sameGuid(data, &EAX_NULL_GUID)))
            return false;
        setEnabled(sameGuid(data, effect));
        return true;
    default:
        return false;
    }
}

static bool setReverbSlot(unsigned long property, const void *data, unsigned long size)
{
    if (property == EAX_REVERB_ENVIRONMENT)
        return size >= sizeof(unsigned int) &&
               segaapiReverbSetEnvironment(*(const unsigned int *)data);
    return setSlot(property, data, size, &EAX_REVERB_EFFECT, segaapiReverbSetEnabled,
                   segaapiReverbSetVolume);
}

/* EmuChorusParams has the layout of the EAX structure, whose fields the other properties set. */
static bool setChorusSlot(unsigned long property, const void *data, unsigned long size)
{
    EmuChorusParams params;

    if (!segaapiChorusGetParams(&params))
        return false;
    if (property > EAX_CHORUS_DELAY)
        return setSlot(property, data, size, &EAX_CHORUS_EFFECT, segaapiChorusSetEnabled,
                       segaapiChorusSetVolume);
    if (property == EAX_CHORUS_ALL)
    {
        if (size < sizeof(params))
            return false;
        memcpy(&params, data, sizeof(params));
        return segaapiChorusSetParams(&params);
    }
    if (size < sizeof(float))
        return false;
    switch (property)
    {
    case EAX_CHORUS_WAVEFORM:
        memcpy(&params.waveform, data, sizeof(params.waveform));
        break;
    case EAX_CHORUS_PHASE:
        memcpy(&params.phase, data, sizeof(params.phase));
        break;
    case EAX_CHORUS_RATE:
        memcpy(&params.rate, data, sizeof(params.rate));
        break;
    case EAX_CHORUS_DEPTH:
        memcpy(&params.depth, data, sizeof(params.depth));
        break;
    case EAX_CHORUS_FEEDBACK:
        memcpy(&params.feedback, data, sizeof(params.feedback));
        break;
    case EAX_CHORUS_DELAY:
        memcpy(&params.delay, data, sizeof(params.delay));
        break;
    default:
        return false;
    }
    return segaapiChorusSetParams(&params);
}

int SEGAAPI_SetGlobalEAXProperty(GUID *guid, unsigned long ulProperty, void *pData, unsigned long ulDataSize)
{
    unsigned long property = ulProperty & ~EAX_DEFERRED;
    int status;

    pthread_mutex_lock(&lock);
    if (!initialized)
        status = SEGA_ERROR_INIT_FAILED;
    else if (!guid || !pData)
        status = SEGA_ERROR_BAD_PARAM;
    else if (sameGuid(guid, &EAXPROPERTYID_EAX40_SEGA_Custom))
        status = accessFxReturn(ulProperty, pData, ulDataSize, true);
    else if (sameGuid(guid, &EAXPROPERTYID_EAX40_FXSlot0) && setReverbSlot(property, pData, ulDataSize))
        status = SEGA_SUCCESS;
    else if (sameGuid(guid, &EAXPROPERTYID_EAX40_FXSlot1) && setChorusSlot(property, pData, ulDataSize))
        status = SEGA_SUCCESS;
    else
    {
        log_warn(plfSegaapi, "EAX property 0x%lx of {%08lx-...} is not supported", ulProperty, guid->Data1);
        status = SEGA_ERROR_FAIL;
    }
    return finish(status) == SEGA_SUCCESS;
}

int SEGAAPI_GetGlobalEAXProperty(GUID *guid, unsigned long ulProperty, void *pData, unsigned long ulDataSize)
{
    int status;

    pthread_mutex_lock(&lock);
    if (!initialized)
        status = SEGA_ERROR_INIT_FAILED;
    else if (!guid || !pData)
        status = SEGA_ERROR_BAD_PARAM;
    else if (sameGuid(guid, &EAXPROPERTYID_EAX40_SEGA_Custom))
        status = accessFxReturn(ulProperty, pData, ulDataSize, false);
    else
    {
        log_warn(plfSegaapi, "Reading EAX property 0x%lx of {%08lx-...} is not supported", ulProperty,
                 guid->Data1);
        status = SEGA_ERROR_FAIL;
    }
    return finish(status) == SEGA_SUCCESS;
}

/* The digital output is not emulated: its settings are only stored. */
int SEGAAPI_SetSPDIFOutChannelStatus(unsigned int dwChannelStatus, unsigned int dwExtChannelStatus)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    spdifStatus[0] = dwChannelStatus;
    spdifStatus[1] = dwExtChannelStatus;
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_GetSPDIFOutChannelStatus(unsigned int *pdwChannelStatus, unsigned int *pdwExtChannelStatus)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    if (!pdwChannelStatus || !pdwExtChannelStatus)
        return finish(SEGA_ERROR_BAD_PARAM);
    *pdwChannelStatus = spdifStatus[0];
    *pdwExtChannelStatus = spdifStatus[1];
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_SetSPDIFOutSampleRate(SPDIFOutputSampleRate dwSamplingRate)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    if ((unsigned int)dwSamplingRate > SPDIFOUT_96KHZ)
        return finish(SEGA_ERROR_FAIL);
    spdifSampleRate = dwSamplingRate;
    return finish(SEGA_SUCCESS);
}

SPDIFOutputSampleRate SEGAAPI_GetSPDIFOutSampleRate(void)
{
    SPDIFOutputSampleRate sampleRate;

    pthread_mutex_lock(&lock);
    sampleRate = initialized ? spdifSampleRate : SPDIFOUT_48KHZ;
    finish(initialized ? SEGA_SUCCESS : SEGA_ERROR_INIT_FAILED);
    return sampleRate;
}

int SEGAAPI_SetSPDIFOutChannelRouting(unsigned int dwChannel, Routing dwSource)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    if (dwChannel > 1 || (dwSource != UNUSED_PORT && (unsigned int)dwSource > REAR_RIGHT_PORT))
        return finish(SEGA_ERROR_FAIL);
    spdifRouting[dwChannel] = dwSource;
    return finish(SEGA_SUCCESS);
}

Routing SEGAAPI_GetSPDIFOutChannelRouting(unsigned int dwChannel)
{
    Routing source = UNUSED_PORT;
    int status = SEGA_SUCCESS;

    pthread_mutex_lock(&lock);
    if (!initialized)
        status = SEGA_ERROR_INIT_FAILED;
    else if (dwChannel > 1)
        status = SEGA_ERROR_FAIL;
    else
        source = spdifRouting[dwChannel];
    finish(status);
    return source;
}

static bool validIO(SoundBoardIO io)
{
    return (unsigned int)io <= OUT_REAR_RIGHT || io == OUT_OPTICAL_LEFT || io == OUT_OPTICAL_RIGHT ||
           io == IN_LINEIN_LEFT || io == IN_LINEIN_RIGHT;
}

static void writeIOVolume(SoundBoardIO io, unsigned int volume)
{
    unsigned int level = volume >> 16;

    ioVolumes[io] = level << 16;
    /* Guess: the level is taken as linear. The games only ever set the maximum. */
    if ((unsigned int)io < EMU_OUTPUT_CHANNELS)
        emuMixerSetOutputGain(&mixer, io, (float)level / 0xffff);
}

int SEGAAPI_SetIOVolume(SoundBoardIO dwPhysIO, unsigned int dwVolume)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    if (!validIO(dwPhysIO))
        return finish(SEGA_ERROR_FAIL);
    writeIOVolume(dwPhysIO, dwVolume);
    return finish(SEGA_SUCCESS);
}

unsigned int SEGAAPI_GetIOVolume(SoundBoardIO dwPhysIO)
{
    unsigned int volume = VOL_MAX;
    int status = SEGA_SUCCESS;

    pthread_mutex_lock(&lock);
    if (!initialized)
        status = SEGA_ERROR_INIT_FAILED;
    else if (!validIO(dwPhysIO))
        status = SEGA_ERROR_FAIL;
    else
        volume = ioVolumes[dwPhysIO];
    finish(status);
    return volume;
}

void SEGAAPI_SetLastStatus(int LastStatus)
{
    pthread_mutex_lock(&lock);
    finish(LastStatus);
}

int SEGAAPI_GetLastStatus(void)
{
    int status;

    pthread_mutex_lock(&lock);
    status = lastStatus;
    pthread_mutex_unlock(&lock);
    return status;
}

static void setDefaultState(void)
{
    fxReturnRouting[0] = fxReturnRouting[1] = 0;
    spdifRouting[0] = FRONT_LEFT_PORT;
    spdifRouting[1] = FRONT_RIGHT_PORT;
    spdifSampleRate = SPDIFOUT_48KHZ;
    for (unsigned int io = 0; io < IO_COUNT; io++)
        if (validIO(io))
            writeIOVolume(io, io >= IN_LINEIN_LEFT ? 0x99980000u : VOL_MAX);
}

int SEGAAPI_Reset(void)
{
    pthread_mutex_lock(&lock);
    if (!initialized)
        return finish(SEGA_ERROR_INIT_FAILED);
    removeAllBuffers();
    setDefaultState();
    return finish(SEGA_SUCCESS);
}

int SEGAAPI_Init(void)
{
    pthread_mutex_lock(&lock);
    if (initialized)
        return finish(SEGA_SUCCESS);
    emuMixerInit(&mixer);
    mixerClock = (EmuClock){0};
    setDefaultState();
    segaapiReverbInit();
    segaapiChorusInit();
    initialized = true;
    pthread_mutex_unlock(&lock);

    /* The audio thread already renders inside this call, so the lock must be free. */
    if (segaapiOutputStart(render))
        return SEGA_SUCCESS;
    SEGAAPI_Exit();
    SEGAAPI_SetLastStatus(SEGA_ERROR_FAIL);
    return SEGA_ERROR_FAIL;
}

int SEGAAPI_Exit(void)
{
    /* Waits for the audio thread, which takes the lock. */
    segaapiOutputStop();
    pthread_mutex_lock(&lock);
    if (initialized)
    {
        removeAllBuffers();
        segaapiReverbExit();
        segaapiChorusExit();
        emuMixerFree(&mixer);
        initialized = false;
    }
    return finish(SEGA_SUCCESS);
}
