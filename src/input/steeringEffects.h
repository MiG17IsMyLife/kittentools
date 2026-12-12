#pragma once

#include <stdbool.h>
#include <dinput.h>

void steering_effect_release(IDirectInputEffect **effect);
HRESULT steering_effect_update(IDirectInputDevice8A *device, IDirectInputEffect **effect,
                               REFGUID guid, void *params, DWORD size, DWORD duration);
HRESULT steering_effect_renew(IDirectInputDevice8A *device, IDirectInputEffect **effect,
                              REFGUID guid, void *params, DWORD size, DWORD duration);
