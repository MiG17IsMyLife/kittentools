#define DIRECTINPUT_VERSION 0x0800
#include "steeringEffects.h"

void steering_effect_release(IDirectInputEffect **effect)
{
    if (*effect) {
        IDirectInputEffect_Stop(*effect);
        IDirectInputEffect_Release(*effect);
        *effect = NULL;
    }
}

static HRESULT update_effect(IDirectInputDevice8A *device, IDirectInputEffect **effect,
                             REFGUID guid, void *params, DWORD size, DWORD duration, bool renew)
{
    DWORD axis = DIJOFS_X;
    LONG direction = renew ? 0 : DI_FFNOMINALMAX;
    DIEFFECT settings = {
        .dwSize = sizeof(settings),
        .dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS,
        .dwDuration = duration,
        .dwGain = DI_FFNOMINALMAX,
        .dwTriggerButton = DIEB_NOTRIGGER,
        .cAxes = 1,
        .rgdwAxes = &axis,
        .rglDirection = &direction,
        .cbTypeSpecificParams = size,
        .lpvTypeSpecificParams = params,
    };

    HRESULT result;
    if (*effect) {
        DWORD flags = DIEP_TYPESPECIFICPARAMS;
        if (renew)
            flags |= DIEP_DIRECTION | DIEP_START;
        result = IDirectInputEffect_SetParameters(*effect, &settings, flags);
        if (SUCCEEDED(result)) {
            if (renew)
                return result;
            DWORD status = 0;
            result = IDirectInputEffect_GetEffectStatus(*effect, &status);
            if (SUCCEEDED(result) && (status & DIEGES_PLAYING))
                return result;
            result = IDirectInputEffect_Start(*effect, 1, 0);
            if (SUCCEEDED(result))
                return result;
        }
        steering_effect_release(effect);
    }
    result = IDirectInputDevice8_CreateEffect(device, guid, &settings, effect, NULL);
    if (SUCCEEDED(result))
        result = IDirectInputEffect_Start(*effect, 1, 0);
    if (FAILED(result))
        steering_effect_release(effect);
    return result;
}

HRESULT steering_effect_update(IDirectInputDevice8A *device, IDirectInputEffect **effect,
                               REFGUID guid, void *params, DWORD size, DWORD duration)
{
    return update_effect(device, effect, guid, params, size, duration, false);
}

HRESULT steering_effect_renew(IDirectInputDevice8A *device, IDirectInputEffect **effect,
                              REFGUID guid, void *params, DWORD size, DWORD duration)
{
    return update_effect(device, effect, guid, params, size, duration, true);
}
