#include "segaapi_chorus.h"

#include "../../log/log.h"
#include "segaapi_driver_files.h"

#include <math.h>
#include <windows.h>

static EmuChorus *chorus;
static bool enabled;
static float volume;

void segaapiChorusInit(void)
{
    char sblfx[MAX_PATH];

    enabled = true;
    volume = 1.0f;
    if (segaapiFindDriverFile("sblfx.ko", sblfx, sizeof(sblfx)))
        chorus = emuChorusCreate(sblfx);
    if (chorus)
        log_info(plfSegaapi, "Chorus: the sound board's program from %s", sblfx);
}

void segaapiChorusExit(void)
{
    emuChorusFree(chorus);
    chorus = NULL;
}

bool segaapiChorusAvailable(void)
{
    return chorus != NULL;
}

void segaapiChorusSetEnabled(bool on)
{
    enabled = on;
}

void segaapiChorusSetVolume(int millibels)
{
    volume = millibels <= -10000 ? 0.0f : powf(10.0f, fminf((float)millibels, 0.0f) / 2000.0f);
}

bool segaapiChorusGetParams(EmuChorusParams *params)
{
    if (!chorus)
        return false;
    *params = emuChorusParams(chorus);
    return true;
}

bool segaapiChorusSetParams(const EmuChorusParams *params)
{
    return chorus && emuChorusSetParams(chorus, params);
}

void segaapiChorusProcess(float *const buses[EMU_BUS_COUNT], size_t frames)
{
    if (chorus && enabled)
        emuChorusProcess(chorus, buses, frames, volume);
}
