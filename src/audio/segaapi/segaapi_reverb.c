#include "segaapi_reverb.h"

#include "../../log/log.h"
#include "emu_reverb.h"
#include "segaapi_driver_files.h"
#include "xaudio2_reverb.h"

#include <math.h>
#include <windows.h>

#define EAX_ENVIRONMENT_BATHROOM 3

static EmuReverb *board;
static bool substitute;
static bool enabled;
static float volume;

void segaapiReverbInit(void)
{
    char ctaudfx[MAX_PATH];
    char ha10kx[MAX_PATH];

    enabled = true;
    volume = 1.0f;
    if (segaapiFindDriverFile("ctaudfx.ko", ctaudfx, sizeof(ctaudfx)) &&
        segaapiFindDriverFile("ha10kx.ko", ha10kx, sizeof(ha10kx)))
        board = emuReverbCreate(ctaudfx, ha10kx);
    if (board)
    {
        log_info(plfSegaapi, "Reverb: the sound board's program from %s", ctaudfx);
        return;
    }
    substitute = xaudio2ReverbCreate();
    if (substitute)
        log_warn(plfSegaapi, "Reverb: no usable sound driver in " SEGAAPI_DRIVER_DIR
                             ", XAudio2's reverb is used and only approximates the board");
    else
        log_error(plfSegaapi, "Reverb: not available");
}

void segaapiReverbExit(void)
{
    emuReverbFree(board);
    board = NULL;
    if (substitute)
        xaudio2ReverbFree();
    substitute = false;
}

void segaapiReverbSetEnabled(bool on)
{
    enabled = on;
}

void segaapiReverbSetVolume(int millibels)
{
    volume = millibels <= -10000 ? 0.0f : powf(10.0f, fminf((float)millibels, 0.0f) / 2000.0f);
}

bool segaapiReverbSetEnvironment(unsigned int environment)
{
    if (board)
        return emuReverbSetEnvironment(board, environment);
    if (!substitute || environment != EAX_ENVIRONMENT_BATHROOM)
        return false;
    xaudio2ReverbReset();
    return true;
}

void segaapiReverbProcess(float *const buses[EMU_BUS_COUNT], size_t frames)
{
    if (!enabled)
        return;
    if (board)
        emuReverbProcess(board, buses, frames, volume);
    else if (substitute)
        xaudio2ReverbProcess(buses, frames, volume);
}
