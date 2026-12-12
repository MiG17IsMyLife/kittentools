#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <xaudio2.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "es1Audio.h"
#include "elfLoader/elfLoader.h"
#include "log/log.h"

enum { AUDIO_QUEUE_LENGTH = 8, MIXER_CHANNELS = 16 };

typedef struct
{
    int32_t volume[MIXER_CHANNELS][2];
    int32_t maximum[MIXER_CHANNELS];
    uint32_t changed[MIXER_CHANNELS];
} GuestMixer;

static SRWLOCK audioLock = SRWLOCK_INIT;
static IXAudio2 *engine;
static IXAudio2MasteringVoice *master;
static IXAudio2SourceVoice *source;
static unsigned char *packets[AUDIO_QUEUE_LENGTH];
static unsigned head, queued, frameBytes, channelCount, periodFrames;
static bool started;
static void *(*originalDlsym)(void *handle, const char *name);

static void close_audio(void)
{
    if (source)
        IXAudio2SourceVoice_DestroyVoice(source);
    if (master)
        IXAudio2MasteringVoice_DestroyVoice(master);
    if (engine)
        IXAudio2_Release(engine);
    source = NULL;
    master = NULL;
    engine = NULL;
    started = false;
    head = queued = 0;
    for (size_t i = 0; i < AUDIO_QUEUE_LENGTH; ++i)
    {
        free(packets[i]);
        packets[i] = NULL;
    }
}

static int ns_audio_init(const char *card, const char *device, unsigned channels, unsigned bits,
                         unsigned rate, unsigned period, GuestMixer *mixer)
{
    if ((channels != 1 && channels != 2 && channels != 6) ||
        (bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
        rate < 8000 || rate > 192000 || !period || period > rate)
        return -1;

    static const GUID pcmSubtype = {1, 0, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
    unsigned block = channels * (bits / 8);
    WAVEFORMATEXTENSIBLE format = {
        .Format = {
            .wFormatTag = WAVE_FORMAT_EXTENSIBLE, .nChannels = channels, .nSamplesPerSec = rate,
            .nAvgBytesPerSec = rate * block, .nBlockAlign = block, .wBitsPerSample = bits,
            .cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX),
        },
        .Samples.wValidBitsPerSample = bits,
        .dwChannelMask = channels == 6 ? 0x3f : channels == 2 ? 0x03 : 0x04,
        .SubFormat = pcmSubtype,
    };

    AcquireSRWLockExclusive(&audioLock);
    close_audio();
    HRESULT result = XAudio2Create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (SUCCEEDED(result))
        result = IXAudio2_CreateMasteringVoice(engine, &master, XAUDIO2_DEFAULT_CHANNELS,
                    XAUDIO2_DEFAULT_SAMPLERATE, 0, NULL, NULL, AudioCategory_GameMedia);
    if (SUCCEEDED(result))
        result = IXAudio2_CreateSourceVoice(engine, &source, &format.Format, 0, 1.0f, NULL, NULL, NULL);
    if (FAILED(result))
    {
        close_audio();
        ReleaseSRWLockExclusive(&audioLock);
        log_error(plfMisc, "ES1 audio initialization failed: 0x%08lx", (unsigned long)result);
        return -1;
    }
    frameBytes = block;
    channelCount = channels;
    periodFrames = period;
    if (mixer)
    {
        memset(mixer, 0, sizeof(*mixer));
        mixer->volume[0][0] = mixer->volume[0][1] = mixer->maximum[0] = 100;
    }
    ReleaseSRWLockExclusive(&audioLock);
    log_info(plfMisc, "ES1 audio: %u channels, %u Hz, %u-bit PCM", channels, rate, bits);
    return 0;
}

static int ns_audio_term(const char *card)
{
    AcquireSRWLockExclusive(&audioLock);
    close_audio();
    ReleaseSRWLockExclusive(&audioLock);
    return 0;
}

static int ns_audio_start(void)
{
    AcquireSRWLockExclusive(&audioLock);
    if (source && !started)
        started = SUCCEEDED(IXAudio2SourceVoice_Start(source, 0, XAUDIO2_COMMIT_NOW));
    int result = started ? 0 : -1;
    ReleaseSRWLockExclusive(&audioLock);
    return result;
}

static void reclaim_packets(void)
{
    XAUDIO2_VOICE_STATE state;
    IXAudio2SourceVoice_GetState(source, &state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    while (queued > state.BuffersQueued)
    {
        free(packets[head]);
        packets[head] = NULL;
        head = (head + 1) % AUDIO_QUEUE_LENGTH;
        --queued;
    }
}

static int ns_audio_wait(int timeout)
{
    uint64_t start = GetTickCount64();
    for (;;)
    {
        AcquireSRWLockExclusive(&audioLock);
        if (!source)
        {
            ReleaseSRWLockExclusive(&audioLock);
            return -1;
        }
        reclaim_packets();
        if (queued < AUDIO_QUEUE_LENGTH)
        {
            int available = (int)((AUDIO_QUEUE_LENGTH - queued) * periodFrames);
            ReleaseSRWLockExclusive(&audioLock);
            return available;
        }
        ReleaseSRWLockExclusive(&audioLock);
        if (timeout >= 0 && GetTickCount64() - start >= (unsigned)timeout)
            return 0;
        Sleep(1);
    }
}

static int ns_audio_write(const void *data, int frames)
{
    if (!data || frames < 0)
        return -1;
    if (!frames)
        return 0;
    if (ns_audio_wait(1000) <= 0)
        return -1;

    AcquireSRWLockExclusive(&audioLock);
    if (!source || queued >= AUDIO_QUEUE_LENGTH || (unsigned)frames > XAUDIO2_MAX_BUFFER_BYTES / frameBytes)
    {
        ReleaseSRWLockExclusive(&audioLock);
        return -1;
    }
    unsigned size = (unsigned)frames * frameBytes;
    unsigned char *copy = malloc(size);
    if (!copy)
    {
        ReleaseSRWLockExclusive(&audioLock);
        return -1;
    }
    if (channelCount == 6)
    {
        /* ALSA surround51 orders the rear pair before centre and LFE. */
        static const unsigned order[] = {0, 1, 4, 5, 2, 3};
        const unsigned char *samples = data;
        size_t sampleBytes = frameBytes / 6;
        for (int frame = 0; frame < frames; ++frame)
        {
            size_t offset = (size_t)frame * frameBytes;
            for (size_t ch = 0; ch < 6; ++ch)
                memcpy(copy + offset + ch * sampleBytes, samples + offset + order[ch] * sampleBytes, sampleBytes);
        }
    }
    else
        memcpy(copy, data, size);

    XAUDIO2_BUFFER buffer = {.AudioBytes = size, .pAudioData = copy};
    HRESULT result = IXAudio2SourceVoice_SubmitSourceBuffer(source, &buffer, NULL);
    if (SUCCEEDED(result))
    {
        packets[(head + queued) % AUDIO_QUEUE_LENGTH] = copy;
        ++queued;
    }
    else
        free(copy);
    ReleaseSRWLockExclusive(&audioLock);
    return SUCCEEDED(result) ? 0 : -1;
}

static int ns_audio_mix_status(int channel)
{
    return channel == 0; /* Software master volume. */
}

static int ns_audio_mix_update(GuestMixer *mixer)
{
    if (!mixer)
        return -1;
    AcquireSRWLockExclusive(&audioLock);
    HRESULT result = S_OK;
    if (source && mixer->changed[0] && mixer->maximum[0] > 0)
    {
        float gain = (float)mixer->volume[0][0] / mixer->maximum[0];
        if (gain < 0.0f)
            gain = 0.0f;
        if (gain > 1.0f)
            gain = 1.0f;
        result = IXAudio2SourceVoice_SetVolume(source, gain, XAUDIO2_COMMIT_NOW);
    }
    memset(mixer->changed, 0, sizeof(mixer->changed));
    ReleaseSRWLockExclusive(&audioLock);
    return SUCCEEDED(result) ? 0 : -1;
}

static bool is_ns_audio_library(void *handle)
{
    if (!elf_is_guest_library(handle))
        return false;
    const ElfLoader *library = handle;
    const char *basename = library->path;
    for (const char *part = basename; *part; ++part)
        if (*part == '/' || *part == '\\')
            basename = part + 1;
    return _stricmp(basename, "nsAdrv.dll") == 0;
}

static void *es1_dlsym(void *handle, const char *name)
{
    static const struct { const char *name; void *address; } symbols[] = {
        {"nsAdrv_init", ns_audio_init},
        {"nsAdrv_term", ns_audio_term},
        {"nsAdrv_start", ns_audio_start},
        {"nsAdrv_wait", ns_audio_wait},
        {"nsAdrv_write", ns_audio_write},
        {"nsAdrv_mixsts", ns_audio_mix_status},
        {"nsAdrv_mixup", ns_audio_mix_update},
    };
    if (name && strncmp(name, "nsAdrv_", 7) == 0 && is_ns_audio_library(handle))
    {
        for (size_t index = 0; index < sizeof(symbols) / sizeof(symbols[0]); ++index)
            if (strcmp(name, symbols[index].name) == 0)
                return symbols[index].address;
    }
    return originalDlsym ? originalDlsym(handle, name) : NULL;
}

void es1_audio_install(void)
{
    originalDlsym = elf_interpose_import("dlsym", es1_dlsym);
}
