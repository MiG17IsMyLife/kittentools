#include "xaudio2_reverb.h"

#include "emu_effect_level.h"
#include "emu_mixer.h"
#include "emu_reverb.h"
#include "emu_units.h"

#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <mmreg.h>
#include <xapo.h>
#include <xaudio2fx.h>

#define BLOCK_FRAMES 480
#define SETTLE_BLOCKS 50
#define FRONT_LEFT 0
#define REAR_LEFT 4

/* XAUDIO2FX_REVERB_PARAMETERS of Windows 10, which the MinGW headers lack. */
#pragma pack(push, 1)
typedef struct
{
    float wetDryMix;
    UINT32 reflectionsDelay;
    BYTE reverbDelay;
    BYTE rearDelay;
    BYTE sideDelay;
    BYTE positionLeft;
    BYTE positionRight;
    BYTE positionMatrixLeft;
    BYTE positionMatrixRight;
    BYTE earlyDiffusion;
    BYTE lateDiffusion;
    BYTE lowEqGain;
    BYTE lowEqCutoff;
    BYTE highEqGain;
    BYTE highEqCutoff;
    float roomFilterFrequency;
    float roomFilterMain;
    float roomFilterHF;
    float reflectionsGain;
    float reverbGain;
    float decayTime;
    float density;
    float roomSize;
    BOOL disableLateField;
} ReverbParameters;
#pragma pack(pop)

enum
{
    FRONT,
    REAR,
    PAIR_COUNT,
};

/*
 * Fitted to the response of the board's program in the Bathroom environment: level per octave
 * and over time, decay time per octave, and how alike the speakers sound.
 */
static const ReverbParameters bathroom[PAIR_COUNT] = {
    {
        .wetDryMix = 100.0f,
        .reflectionsDelay = 9,
        .reverbDelay = 20,
        .positionLeft = 14,
        .positionRight = 15,
        .positionMatrixLeft = 27,
        .positionMatrixRight = 26,
        .earlyDiffusion = 14,
        .lateDiffusion = 15,
        .lowEqGain = 1,
        .lowEqCutoff = 3,
        .highEqGain = 6,
        .highEqCutoff = 9,
        .roomFilterFrequency = 6065.0f,
        .roomFilterMain = -12.75f,
        .roomFilterHF = -14.65f,
        .reflectionsGain = 9.93f,
        .reverbGain = 11.94f,
        .decayTime = 1.17f,
        .density = 91.83f,
        .roomSize = 82.28f,
    },
    {
        .wetDryMix = 100.0f,
        .reflectionsDelay = 9,
        .reverbDelay = 1,
        .positionLeft = 14,
        .positionRight = 10,
        .positionMatrixLeft = 26,
        .positionMatrixRight = 26,
        .earlyDiffusion = 15,
        .lateDiffusion = 15,
        .lowEqGain = 1,
        .lowEqCutoff = 5,
        .highEqGain = 5,
        .highEqCutoff = 11,
        .roomFilterFrequency = 7599.0f,
        .roomFilterMain = -2.45f,
        .roomFilterHF = -15.77f,
        .reflectionsGain = -2.73f,
        .reverbGain = 4.3f,
        .decayTime = 1.23f,
        .density = 99.83f,
        .roomSize = 91.09f,
    },
};

static const unsigned int firstChannel[PAIR_COUNT] = {FRONT_LEFT, REAR_LEFT};

static IXAPO *effects[PAIR_COUNT];

static WAVEFORMATEX floatFormat(WORD channels)
{
    return (WAVEFORMATEX){
        .wFormatTag = WAVE_FORMAT_IEEE_FLOAT,
        .nChannels = channels,
        .nSamplesPerSec = EMU_SAMPLE_RATE,
        .nAvgBytesPerSec = EMU_SAMPLE_RATE * channels * sizeof(float),
        .nBlockAlign = (WORD)(channels * sizeof(float)),
        .wBitsPerSample = 8 * sizeof(float),
    };
}

static HRESULT setUp(IUnknown *unknown, unsigned int pair)
{
    IXAPOParameters *parameters = NULL;
    WAVEFORMATEX format = floatFormat(2);
    XAPO_LOCKFORPROCESS_BUFFER_PARAMETERS lock = {&format, BLOCK_FRAMES};
    HRESULT hr = IUnknown_QueryInterface(unknown, &IID_IXAPO, (void **)&effects[pair]);

    if (SUCCEEDED(hr))
        hr = IUnknown_QueryInterface(unknown, &IID_IXAPOParameters, (void **)&parameters);
    if (SUCCEEDED(hr))
        hr = IXAPO_LockForProcess(effects[pair], 1, &lock, 1, &lock);
    if (SUCCEEDED(hr))
        IXAPOParameters_SetParameters(parameters, &bathroom[pair], sizeof(bathroom[pair]));
    if (parameters)
        IXAPOParameters_Release(parameters);
    return hr;
}

static bool processBlock(IXAPO *effect, float *in, float *out, size_t frames)
{
    XAPO_PROCESS_BUFFER_PARAMETERS source = {in, XAPO_BUFFER_VALID, (UINT32)frames};
    XAPO_PROCESS_BUFFER_PARAMETERS target = {out, XAPO_BUFFER_VALID, (UINT32)frames};

    IXAPO_Process(effect, 1, &source, 1, &target, TRUE);
    return target.BufferFlags == XAPO_BUFFER_VALID;
}

/* The effect glides to new parameters; until then the dry sound leaks through. */
static void settle(IXAPO *effect)
{
    float in[BLOCK_FRAMES * 2] __attribute__((aligned(16))) = {0};
    float out[BLOCK_FRAMES * 2] __attribute__((aligned(16)));

    for (int block = 0; block < SETTLE_BLOCKS; block++)
        processBlock(effect, in, out, BLOCK_FRAMES);
}

bool xaudio2ReverbCreate(void)
{
    for (unsigned int pair = 0; pair < PAIR_COUNT; pair++)
    {
        IUnknown *unknown = NULL;
        HRESULT hr = CreateAudioReverb(&unknown);

        if (SUCCEEDED(hr))
        {
            hr = setUp(unknown, pair);
            IUnknown_Release(unknown);
        }
        if (FAILED(hr))
        {
            xaudio2ReverbFree();
            return false;
        }
        settle(effects[pair]);
    }
    return true;
}

void xaudio2ReverbFree(void)
{
    for (unsigned int pair = 0; pair < PAIR_COUNT; pair++)
    {
        if (!effects[pair])
            continue;
        IXAPO_UnlockForProcess(effects[pair]);
        IXAPO_Release(effects[pair]);
        effects[pair] = NULL;
    }
}

void xaudio2ReverbReset(void)
{
    for (unsigned int pair = 0; pair < PAIR_COUNT; pair++)
        IXAPO_Reset(effects[pair]);
}

void xaudio2ReverbProcess(float *const buses[EMU_BUS_COUNT], size_t frames, float volume)
{
    /* Two equal inputs, not one: with one the effect gives both sides the same sound. */
    float in[BLOCK_FRAMES * 2] __attribute__((aligned(16)));
    float out[BLOCK_FRAMES * 2] __attribute__((aligned(16)));

    for (size_t done = 0; done < frames;)
    {
        size_t count = frames - done < BLOCK_FRAMES ? frames - done : BLOCK_FRAMES;

        for (size_t i = 0; i < count; i++)
            in[i * 2] = in[i * 2 + 1] = buses[EMU_REVERB_BUS][done + i] * EMU_SQRT_HALF;
        for (unsigned int pair = 0; pair < PAIR_COUNT; pair++)
        {
            float *left = buses[firstChannel[pair]] + done;
            float *right = buses[firstChannel[pair] + 1] + done;

            if (!processBlock(effects[pair], in, out, count))
                continue;
            for (size_t i = 0; i < count; i++)
            {
                left[i] += volume * out[i * 2];
                right[i] += volume * out[i * 2 + 1];
            }
        }
        done += count;
    }
}
