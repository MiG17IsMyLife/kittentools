#define DIRECTINPUT_VERSION 0x0800
#include <stdlib.h>

#include "wmmt4Ffb.h"
#include "wmmt4Config.h"
#include "../str3.h"
#include "input/wheel.h"
#include "input/steeringEffects.h"
#include "log/log.h"

enum {
    WAIT_MS = 50, FRAME_TIMEOUT_MS = 250,
    EFFECT_RENEW_MS = 250, EFFECT_LEASE_US = 1000000,
};

enum { EFFECT_SPRING, EFFECT_DAMPER, EFFECT_CONSTANT, EFFECT_COUNT };

typedef struct {
    REFGUID type;
    const char *name;
    IDirectInputEffect *handle;
    bool reported;
} FfbEffect;

typedef struct {
    LONG gain;
    LONG torqueWeight;
    LONG roadWeight;
    LONG springGain;
    LONG damperGain;
    LONG baseDamper;
    LONG deadband;
    bool invert;
} FfbSettings;

static SRWLOCK stateLock = SRWLOCK_INIT;
static INIT_ONCE shutdownOnce = INIT_ONCE_STATIC_INIT;
static HANDLE worker, updateEvent;
static bool stopping, active;
static ULONGLONG lastFrame;
static Str3Forces requested;
static FfbSettings settings;

static LONG clamp(LONG value, LONG minimum, LONG maximum)
{
    if (value < minimum)
        return minimum;
    return value > maximum ? maximum : value;
}

static void receive_forces(const Str3Forces *forces)
{
    AcquireSRWLockExclusive(&stateLock);
    bool changed = active != (forces != NULL);
    active = forces != NULL;
    if (active) {
        changed |= requested.torque != forces->torque || requested.reflect != forces->reflect ||
                   requested.spring != forces->spring || requested.viscosity != forces->viscosity;
        requested = *forces;
        lastFrame = GetTickCount64();
    }
    ReleaseSRWLockExclusive(&stateLock);
    if (changed)
        SetEvent(updateEvent);
}

static LONG constant_force(const Str3Forces *forces)
{
    LONG torque = (LONG)forces->torque - STR3_NEUTRAL_TORQUE;
    LONG reflect = clamp(forces->reflect, -STR3_COEFFICIENT_MAX, STR3_COEFFICIENT_MAX);
    LONG torqueForce = (int64_t)torque * settings.gain * settings.torqueWeight / (STR3_NEUTRAL_TORQUE * 100);
    LONG roadForce = reflect * settings.gain * settings.roadWeight / (STR3_COEFFICIENT_MAX * 100);
    LONG magnitude = clamp(torqueForce + roadForce, -DI_FFNOMINALMAX, DI_FFNOMINALMAX);
    return settings.invert ? -magnitude : magnitude;
}

static void apply_effect(IDirectInputDevice8A *wheel, FfbEffect *effect, void *params,
                         DWORD size, LONG strength)
{
    if (strength == 0 && !effect->handle)
        return;
    HRESULT result = steering_effect_renew(wheel, &effect->handle, effect->type, params, size, EFFECT_LEASE_US);
    if (!effect->reported) {
        if (SUCCEEDED(result))
            log_info(plfFFB, "STR3: DirectInput %s started (%ld)", effect->name, strength);
        else
            log_warn(plfFFB, "STR3: DirectInput %s failed (%08lx)", effect->name, (unsigned long)result);
        effect->reported = true;
    }
}

static void apply_condition(IDirectInputDevice8A *wheel, FfbEffect *effect, LONG coefficient, LONG deadband)
{
    DICONDITION condition = {
        .lPositiveCoefficient = coefficient,
        .lNegativeCoefficient = coefficient,
        .dwPositiveSaturation = DI_FFNOMINALMAX,
        .dwNegativeSaturation = DI_FFNOMINALMAX,
        .lDeadBand = deadband,
    };
    apply_effect(wheel, effect, &condition, sizeof(condition), coefficient);
}

static void release_effects(FfbEffect effects[EFFECT_COUNT])
{
    for (size_t i = 0; i < EFFECT_COUNT; ++i)
        steering_effect_release(&effects[i].handle);
}

static DWORD WINAPI run_effects(void *device)
{
    IDirectInputDevice8A *wheel = device;
    FfbEffect effects[EFFECT_COUNT] = {
        [EFFECT_SPRING] = {.type = &GUID_Spring, .name = "spring"},
        [EFFECT_DAMPER] = {.type = &GUID_Damper, .name = "damper"},
        [EFFECT_CONSTANT] = {.type = &GUID_ConstantForce, .name = "constant force"},
    };
    bool torqueReported = false;
    ULONGLONG lastUpdate = 0;

    for (;;) {
        DWORD wake = WaitForSingleObject(updateEvent, WAIT_MS);
        AcquireSRWLockShared(&stateLock);
        bool stop = stopping;
        ULONGLONG now = GetTickCount64();
        bool running = active && now - lastFrame < FRAME_TIMEOUT_MS;
        Str3Forces forces = requested;
        ReleaseSRWLockShared(&stateLock);
        if (stop || wake == WAIT_FAILED)
            break;
        if (!running) {
            release_effects(effects);
            lastUpdate = 0;
            continue;
        }
        if (lastUpdate && wake == WAIT_TIMEOUT && now - lastUpdate < EFFECT_RENEW_MS)
            continue;
        lastUpdate = now;

        LONG spring = forces.spring * settings.gain * settings.springGain / (STR3_COEFFICIENT_MAX * 100);
        LONG damper = forces.viscosity * settings.gain * settings.damperGain / (STR3_COEFFICIENT_MAX * 100);
        LONG magnitude = constant_force(&forces);
        if (forces.torque != STR3_NEUTRAL_TORQUE && !torqueReported) {
            log_info(plfFFB, "STR3: first non-neutral torque %u, reflect %d, output %ld",
                     (unsigned int)forces.torque, (int)forces.reflect, magnitude);
            torqueReported = true;
        }

        DICONSTANTFORCE force = {.lMagnitude = magnitude};
        apply_effect(wheel, &effects[EFFECT_CONSTANT], &force, sizeof(force), magnitude);
        apply_condition(wheel, &effects[EFFECT_SPRING], clamp(spring, 0, DI_FFNOMINALMAX), settings.deadband);
        apply_condition(wheel, &effects[EFFECT_DAMPER], clamp(damper, settings.baseDamper, DI_FFNOMINALMAX), 0);
    }

    release_effects(effects);
    return 0;
}

static BOOL CALLBACK shutdown_worker(PINIT_ONCE once, void *parameter, void **context)
{
    (void)once;
    (void)parameter;
    (void)context;
    str3_set_force_sink(NULL);
    AcquireSRWLockExclusive(&stateLock);
    stopping = true;
    ReleaseSRWLockExclusive(&stateLock);
    SetEvent(updateEvent);
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    CloseHandle(updateEvent);
    return TRUE;
}

static void stop_worker(void)
{
    /* Console control and CRT exit may both request shutdown. */
    InitOnceExecuteOnce(&shutdownOnce, shutdown_worker, NULL, NULL);
}

static BOOL WINAPI console_ctrl(DWORD type)
{
    (void)type;
    stop_worker();
    return FALSE;
}

bool wmmt4_ffb_enabled(void)
{
    return !wmmt4_is_terminal() && Wmmt4Config.ffb_enable && Wmmt4Config.ffb_strength > 0;
}

void wmmt4_ffb_init(void)
{
    if (!wmmt4_ffb_enabled())
        return;

    IDirectInputDevice8A *wheel = wheel_ffb_device();
    DIDEVCAPS caps = {.dwSize = sizeof(caps)};
    if (!wheel || FAILED(IDirectInputDevice8_GetCapabilities(wheel, &caps)) ||
        !(caps.dwFlags & DIDC_FORCEFEEDBACK)) {
        log_warn(plfFFB, "STR3: the selected wheel has no DirectInput force feedback");
        return;
    }

    LONG strength = clamp(Wmmt4Config.ffb_strength, 0, 100);
    LONG gain = strength * DI_FFNOMINALMAX / 100;
    settings = (FfbSettings){
        .gain = gain,
        .torqueWeight = clamp(Wmmt4Config.ffb_torque_weight, 0, 500),
        .roadWeight = clamp(Wmmt4Config.ffb_weight, 0, 200),
        .springGain = clamp(Wmmt4Config.ffb_spring, 0, 200),
        .damperGain = clamp(Wmmt4Config.ffb_damper, 0, 200),
        .baseDamper = clamp(Wmmt4Config.ffb_base_damper, 0, 100) * gain / 100,
        .deadband = clamp(Wmmt4Config.ffb_deadband, 0, 1000) * 10,
        .invert = Wmmt4Config.ffb_invert,
    };
    updateEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
    worker = updateEvent ? CreateThread(NULL, 0, run_effects, wheel, 0, NULL) : NULL;
    if (!worker) {
        if (updateEvent)
            CloseHandle(updateEvent);
        log_error(plfFFB, "STR3: could not start the DirectInput worker");
        return;
    }

    SetConsoleCtrlHandler(console_ctrl, TRUE);
    atexit(stop_worker);
    str3_set_force_sink(receive_forces);
    log_info(plfFFB, "STR3: DirectInput force feedback enabled at %ld%% (torque %ld%%, road %ld%%, spring %ld%%, damper %ld%%)",
             strength, settings.torqueWeight, settings.roadWeight, settings.springGain, settings.damperGain);
}
