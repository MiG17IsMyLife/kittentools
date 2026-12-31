#include "segaapi_output.h"

#include "../../log/log.h"
#include "../segaapi_speaker_layout.h"
#include "emu_mixer.h"
#include "emu_units.h"

#define COBJMACROS
#include <windows.h>
#include <mmreg.h>
#include <xaudio2.h>

#define FRAME_BYTES (EMU_OUTPUT_CHANNELS * sizeof(float))
#define MAX_BLOCK_FRAMES 4096
/* The device never holds more than the block it plays and the one it asked for. */
#define BLOCK_COUNT 4

static IXAudio2 *xaudio;
static IXAudio2MasteringVoice *master;
static IXAudio2SourceVoice *source;
static SegaapiRender renderBlock;
static float blocks[BLOCK_COUNT][MAX_BLOCK_FRAMES * EMU_OUTPUT_CHANNELS];
static unsigned int nextBlock;
static bool comInitialized;

double segaapiOutputSeconds(void)
{
    LARGE_INTEGER counter, frequency;

    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
}

static void STDMETHODCALLTYPE onPassStart(IXAudio2VoiceCallback *self, UINT32 bytesRequired)
{
    double seconds = segaapiOutputSeconds();
    size_t frames = (bytesRequired + FRAME_BYTES - 1) / FRAME_BYTES;

    (void)self;
    while (frames > 0)
    {
        size_t count = frames < MAX_BLOCK_FRAMES ? frames : MAX_BLOCK_FRAMES;
        float *block = blocks[nextBlock];
        XAUDIO2_BUFFER buffer = {
            .AudioBytes = (UINT32)(count * FRAME_BYTES),
            .pAudioData = (const BYTE *)block,
        };

        renderBlock(block, count, seconds);
        IXAudio2SourceVoice_SubmitSourceBuffer(source, &buffer, NULL);
        nextBlock = (nextBlock + 1) % BLOCK_COUNT;
        frames -= count;
    }
}

static void STDMETHODCALLTYPE onPassEnd(IXAudio2VoiceCallback *self)
{
    (void)self;
}

static void STDMETHODCALLTYPE onStreamEnd(IXAudio2VoiceCallback *self)
{
    (void)self;
}

static void STDMETHODCALLTYPE onBufferEvent(IXAudio2VoiceCallback *self, void *context)
{
    (void)self;
    (void)context;
}

static void STDMETHODCALLTYPE onVoiceError(IXAudio2VoiceCallback *self, void *context, HRESULT error)
{
    (void)self;
    (void)context;
    log_error(plfSegaapi, "XAudio2 voice error 0x%08lx", (unsigned long)error);
}

static IXAudio2VoiceCallbackVtbl callbackVtbl = {
    .OnVoiceProcessingPassStart = onPassStart,
    .OnVoiceProcessingPassEnd = onPassEnd,
    .OnStreamEnd = onStreamEnd,
    .OnBufferStart = onBufferEvent,
    .OnBufferEnd = onBufferEvent,
    .OnLoopEnd = onBufferEvent,
    .OnVoiceError = onVoiceError,
};
static IXAudio2VoiceCallback callback = {&callbackVtbl};

static HRESULT routeToSpeakers(void)
{
    XAUDIO2_VOICE_DETAILS details;
    DWORD mask = 0;
    float bySource[EMU_OUTPUT_CHANNELS * XAUDIO2_MAX_AUDIO_CHANNELS];
    float byDestination[EMU_OUTPUT_CHANNELS * XAUDIO2_MAX_AUDIO_CHANNELS];

    IXAudio2MasteringVoice_GetVoiceDetails(master, &details);
    if (FAILED(IXAudio2MasteringVoice_GetChannelMask(master, &mask)))
        mask = segaapiDefaultSpeakerMask(details.InputChannels);
    segaapiBuildPhysicalOutputMatrix(details.InputChannels, mask, bySource);
    for (UINT32 out = 0; out < details.InputChannels; out++)
        for (UINT32 in = 0; in < EMU_OUTPUT_CHANNELS; in++)
            byDestination[out * EMU_OUTPUT_CHANNELS + in] = bySource[in * details.InputChannels + out];
    log_info(plfSegaapi, "Output: %u channels at %u Hz", (unsigned int)details.InputChannels,
             (unsigned int)details.InputSampleRate);
    return IXAudio2SourceVoice_SetOutputMatrix(
        source, (IXAudio2Voice *)master, EMU_OUTPUT_CHANNELS, details.InputChannels, byDestination,
        XAUDIO2_COMMIT_NOW);
}

static HRESULT openDevice(void)
{
    WAVEFORMATEX format = {
        .wFormatTag = WAVE_FORMAT_IEEE_FLOAT,
        .nChannels = EMU_OUTPUT_CHANNELS,
        .nSamplesPerSec = EMU_SAMPLE_RATE,
        .nAvgBytesPerSec = EMU_SAMPLE_RATE * FRAME_BYTES,
        .nBlockAlign = FRAME_BYTES,
        .wBitsPerSample = 8 * sizeof(float),
    };
    HRESULT hr = XAudio2Create(&xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);

    if (SUCCEEDED(hr))
        hr = IXAudio2_CreateMasteringVoice(
            xaudio, &master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, NULL, NULL,
            AudioCategory_GameEffects);
    if (SUCCEEDED(hr))
        hr = IXAudio2_CreateSourceVoice(
            xaudio, &source, &format, XAUDIO2_VOICE_NOPITCH, 1.0f, &callback, NULL, NULL);
    if (SUCCEEDED(hr))
        hr = routeToSpeakers();
    if (SUCCEEDED(hr))
        hr = IXAudio2SourceVoice_Start(source, 0, XAUDIO2_COMMIT_NOW);
    return hr;
}

bool segaapiOutputStart(SegaapiRender render)
{
    HRESULT hr;

    renderBlock = render;
    comInitialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    hr = openDevice();
    if (SUCCEEDED(hr))
        return true;
    log_error(plfSegaapi, "Could not open the audio device (0x%08lx)", (unsigned long)hr);
    segaapiOutputStop();
    return false;
}

void segaapiOutputStop(void)
{
    if (source)
        IXAudio2SourceVoice_DestroyVoice(source);
    if (master)
        IXAudio2MasteringVoice_DestroyVoice(master);
    if (xaudio)
        IXAudio2_Release(xaudio);
    if (comInitialized)
        CoUninitialize();
    source = NULL;
    master = NULL;
    xaudio = NULL;
    comInitialized = false;
}
