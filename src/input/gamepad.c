#include <windows.h>
#include <xinput.h>
#include <math.h>
#include <assert.h>
#include <string.h>
#include "inputBackend.h"
#include "../config/config.h"
#include "../log/log.h"

enum {
    GAMEPAD_AXIS_TRIGGER_L = 0,
    GAMEPAD_AXIS_TRIGGER_R = 1,
    GAMEPAD_AXIS_BUTTON    = 2,
};

struct gamepad_axis_map {
    int      kind;
    uint32_t btn_mask;
};

static void gamepad_jvs_read_buttons(uint8_t *gamebtn_out);
static void gamepad_jvs_read_shifter(uint8_t *gear_out);
static void gamepad_jvs_read_analogs(struct input_analog_state *out);
static void gamepad_jvs_read_system(uint8_t *sysbtn_out);
static void gamepad_ffb_init(void);
static void gamepad_ffb_toggle(bool active);
static void gamepad_ffb_constant_force(uint8_t direction, uint8_t force);
static void gamepad_ffb_rumble(uint8_t period, uint8_t force);
static void gamepad_ffb_damper(uint8_t force);
static HRESULT gamepad_config_apply(void);
static uint32_t gamepad_parse_button_map(const char *spec, const char *key);
static struct gamepad_axis_map gamepad_parse_axis_map(const char *spec, const char *key);
static uint16_t gamepad_read_axis(const XINPUT_GAMEPAD *pad, const struct gamepad_axis_map *m);
static bool gamepad_map_pressed(const XINPUT_GAMEPAD *pad, uint32_t mask);


static const struct input_backend gamepad_backend = {
    .jvs_read_buttons   = gamepad_jvs_read_buttons,
    .jvs_read_shifter   = gamepad_jvs_read_shifter,
    .jvs_read_analogs   = gamepad_jvs_read_analogs,
    .jvs_read_system    = gamepad_jvs_read_system,
    .ffb_init           = gamepad_ffb_init,
    .ffb_req_toggle     = gamepad_ffb_toggle,
    .ffb_req_constant_force = gamepad_ffb_constant_force,
    .ffb_req_rumble     = gamepad_ffb_rumble,
    .ffb_req_damper     = gamepad_ffb_damper,
};

const uint16_t max_stick_value = 32767;
/* Apply steering wheel restriction. Real cabs only report about 76% of
    the output value when the wheel is turned to either of its maximum positions. */
const uint16_t max_wheel_value = 24831;

/* XInput reports the triggers as separate bytes and not as part of wButtons,
   so they get pseudo bits above the 16 real button bits. */
#define GAMEPAD_BTN_LEFT_TRIGGER  0x10000u
#define GAMEPAD_BTN_RIGHT_TRIGGER 0x20000u

/* Missing from older SDK versions, and only ever reported by XInputGetStateEx */
#ifndef XINPUT_GAMEPAD_GUIDE
#define XINPUT_GAMEPAD_GUIDE 0x0400
#endif

struct gamepad_button_name {
    const char *name;
    uint32_t mask;
};

static const struct gamepad_button_name gamepad_button_names[] = {
    { "DPAD_UP",        XINPUT_GAMEPAD_DPAD_UP },
    { "UP",             XINPUT_GAMEPAD_DPAD_UP },
    { "DPAD_DOWN",      XINPUT_GAMEPAD_DPAD_DOWN },
    { "DOWN",           XINPUT_GAMEPAD_DPAD_DOWN },
    { "DPAD_LEFT",      XINPUT_GAMEPAD_DPAD_LEFT },
    { "LEFT",           XINPUT_GAMEPAD_DPAD_LEFT },
    { "DPAD_RIGHT",     XINPUT_GAMEPAD_DPAD_RIGHT },
    { "RIGHT",          XINPUT_GAMEPAD_DPAD_RIGHT },
    { "START",          XINPUT_GAMEPAD_START },
    { "BACK",           XINPUT_GAMEPAD_BACK },
    { "SELECT",         XINPUT_GAMEPAD_BACK },
    /* GUIDE is only reported by the undocumented XInputGetStateEx */
    { "GUIDE",          XINPUT_GAMEPAD_GUIDE },
    { "LTHUMB",         XINPUT_GAMEPAD_LEFT_THUMB },
    { "LS",             XINPUT_GAMEPAD_LEFT_THUMB },
    { "LEFT_THUMB",     XINPUT_GAMEPAD_LEFT_THUMB },
    { "RTHUMB",         XINPUT_GAMEPAD_RIGHT_THUMB },
    { "RS",             XINPUT_GAMEPAD_RIGHT_THUMB },
    { "RIGHT_THUMB",    XINPUT_GAMEPAD_RIGHT_THUMB },
    { "LB",             XINPUT_GAMEPAD_LEFT_SHOULDER },
    { "LEFT_SHOULDER",  XINPUT_GAMEPAD_LEFT_SHOULDER },
    { "RB",             XINPUT_GAMEPAD_RIGHT_SHOULDER },
    { "RIGHT_SHOULDER", XINPUT_GAMEPAD_RIGHT_SHOULDER },
    { "LT",             GAMEPAD_BTN_LEFT_TRIGGER },
    { "LEFT_TRIGGER",   GAMEPAD_BTN_LEFT_TRIGGER },
    { "RT",             GAMEPAD_BTN_RIGHT_TRIGGER },
    { "RIGHT_TRIGGER",  GAMEPAD_BTN_RIGHT_TRIGGER },
    { "A",              XINPUT_GAMEPAD_A },
    { "B",              XINPUT_GAMEPAD_B },
    { "X",              XINPUT_GAMEPAD_X },
    { "Y",              XINPUT_GAMEPAD_Y },
};

static DWORD gamepad_device_index;
static uint32_t gamepad_btn_start;
static uint32_t gamepad_btn_view_chg;
static uint32_t gamepad_btn_up;
static uint32_t gamepad_btn_down;
static uint32_t gamepad_btn_left;
static uint32_t gamepad_btn_right;
static uint32_t gamepad_btn_shift_dn;
static uint32_t gamepad_btn_shift_up;
static uint32_t gamepad_btn_coin;

/* Throttle/brake axis bindings, parsed from [xinput] accel/brake. */
static struct gamepad_axis_map gamepad_accel_map;
static struct gamepad_axis_map gamepad_brake_map;

static bool gamepad_token_to_mask(const char *token, uint32_t *mask_out)
{
    size_t i;

    assert(token != NULL);
    assert(mask_out != NULL);

    if (_stricmp(token, "none") == 0) {
        *mask_out = 0;

        return true;
    }

    for (i = 0 ; i < _countof(gamepad_button_names) ; i++) {
        if (_stricmp(token, gamepad_button_names[i].name) == 0) {
            *mask_out = gamepad_button_names[i].mask;
            return true;
        }
    }

    *mask_out = 0;

    return false;
}

static uint32_t gamepad_parse_button_map(const char *spec, const char *key)
{
    uint32_t mask;

    assert(spec != NULL);

    if (gamepad_token_to_mask(spec, &mask)) {
        return mask;
    }

    log_error(plfBoot, "XInput: Unknown button \"%s\" for \"%s\", mapping disabled",
            spec, key);

    return 0;
}

static struct gamepad_axis_map gamepad_parse_axis_map(const char *spec, const char *key)
{
    struct gamepad_axis_map map = { GAMEPAD_AXIS_BUTTON, 0 };
    uint32_t mask;

    if (spec != NULL && gamepad_token_to_mask(spec, &mask)) {
        if (mask == GAMEPAD_BTN_LEFT_TRIGGER) {
            map.kind = GAMEPAD_AXIS_TRIGGER_L;
        } else if (mask == GAMEPAD_BTN_RIGHT_TRIGGER) {
            map.kind = GAMEPAD_AXIS_TRIGGER_R;
        } else {
            map.kind = GAMEPAD_AXIS_BUTTON;
            map.btn_mask = mask;
        }

        return map;
    }

    log_error(plfBoot, "XInput: Invalid %s mapping \"%s\", defaulting to %s",
            key, spec != NULL ? spec : "(null)",
            strcmp(key, "accel") == 0 ? "RT" : "LT");

    if (strcmp(key, "accel") == 0) {
        map.kind = GAMEPAD_AXIS_TRIGGER_R;
    } else {
        map.kind = GAMEPAD_AXIS_TRIGGER_L;
    }

    return map;
}

static bool gamepad_map_pressed(const XINPUT_GAMEPAD *pad, uint32_t mask)
{
    assert(pad != NULL);

    /* The triggers are not part of wButtons */
    if (mask == GAMEPAD_BTN_LEFT_TRIGGER) {
        return pad->bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    }

    if (mask == GAMEPAD_BTN_RIGHT_TRIGGER) {
        return pad->bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    }

    return (pad->wButtons & mask) != 0;
}

static uint16_t gamepad_read_axis(const XINPUT_GAMEPAD *pad, const struct gamepad_axis_map *m)
{
    assert(pad != NULL);
    assert(m != NULL);

    switch (m->kind) {
    case GAMEPAD_AXIS_TRIGGER_L:
        return (uint16_t) pad->bLeftTrigger << 8;
    case GAMEPAD_AXIS_TRIGGER_R:
        return (uint16_t) pad->bRightTrigger << 8;
    case GAMEPAD_AXIS_BUTTON:
        return gamepad_map_pressed(pad, m->btn_mask) ? 0xFFFF : 0;
    default:
        return 0;
    }
}

static bool gamepad_get_state(XINPUT_STATE *out)
{
    assert(out != NULL);

    memset(out, 0, sizeof(*out));

    return XInputGetState(gamepad_device_index, out) == ERROR_SUCCESS;
}

static HRESULT gamepad_config_apply(void)
{
    int index;
    XINPUT_STATE xi;

    index = Config.xinput.deviceIndex;

    if (index < 0 || index >= XUSER_MAX_COUNT) {
        log_warn(plfBoot, "XInput: Invalid device index %i, using 0", index);

        index = 0;
    }

    gamepad_device_index = (DWORD) index;

    gamepad_btn_start = gamepad_parse_button_map(Config.xinput.start, "start");
    gamepad_btn_view_chg = gamepad_parse_button_map(Config.xinput.viewChg, "viewChg");
    gamepad_btn_up = gamepad_parse_button_map(Config.xinput.up, "up");
    gamepad_btn_down = gamepad_parse_button_map(Config.xinput.down, "down");
    gamepad_btn_left = gamepad_parse_button_map(Config.xinput.left, "left");
    gamepad_btn_right = gamepad_parse_button_map(Config.xinput.right, "right");
    gamepad_btn_shift_dn = gamepad_parse_button_map(Config.xinput.shiftDn, "shiftDn");
    gamepad_btn_shift_up = gamepad_parse_button_map(Config.xinput.shiftUp, "shiftUp");
    gamepad_btn_coin = gamepad_parse_button_map(Config.xinput.coin, "coin");

    gamepad_accel_map = gamepad_parse_axis_map(Config.xinput.accel, "accel");
    gamepad_brake_map = gamepad_parse_axis_map(Config.xinput.brake, "brake");

    log_info(plfBoot, "XInput: --- Begin configuration ---");
    log_info(plfBoot, "XInput: Device index . . . . : %i", (int) gamepad_device_index);
    log_info(plfBoot, "XInput: Start button . . . . : %s (0x%04X)",
            Config.xinput.start, gamepad_btn_start);
    log_info(plfBoot, "XInput: View Change button . : %s (0x%04X)",
            Config.xinput.viewChg, gamepad_btn_view_chg);
    log_info(plfBoot, "XInput: Up button  . . . . . : %s (0x%04X)",
            Config.xinput.up, gamepad_btn_up);
    log_info(plfBoot, "XInput: Down button  . . . . : %s (0x%04X)",
            Config.xinput.down, gamepad_btn_down);
    log_info(plfBoot, "XInput: Left button  . . . . : %s (0x%04X)",
            Config.xinput.left, gamepad_btn_left);
    log_info(plfBoot, "XInput: Right button . . . . : %s (0x%04X)",
            Config.xinput.right, gamepad_btn_right);
    log_info(plfBoot, "XInput: Shift Down button  . : %s (0x%04X)",
            Config.xinput.shiftDn, gamepad_btn_shift_dn);
    log_info(plfBoot, "XInput: Shift Up button . . : %s (0x%04X)",
            Config.xinput.shiftUp, gamepad_btn_shift_up);
    log_info(plfBoot, "XInput: Coin button . . . . .: %s (0x%04X)",
            Config.xinput.coin, gamepad_btn_coin);
    log_info(plfBoot, "XInput: Accel source  . . . . : %s",
            Config.xinput.accel);
    log_info(plfBoot, "XInput: Brake source  . . . . : %s",
            Config.xinput.brake);
    log_info(plfBoot, "XInput: ---  End  configuration ---");

    /* Only warn here, the controller may be plugged in later on */
    if (!gamepad_get_state(&xi)) {
        log_warn(plfBoot, "XInput: Controller %i is not connected", (int) gamepad_device_index);
    }

    return S_OK;
}

void gamepad_init(const struct input_backend **backend)
{
    HRESULT hr;

    assert(backend != NULL);

    hr = gamepad_config_apply();

    if (FAILED(hr)) {
        return;
    }

    log_info(plfBoot, "XInput controller initialized");
    *backend = &gamepad_backend;
}

static void gamepad_jvs_read_buttons(uint8_t *gamebtn_out)
{
    uint8_t gamebtn;
    XINPUT_STATE xi;

    assert(gamebtn_out != NULL);

    gamebtn = 0;

    if (gamepad_get_state(&xi)) {
        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_up)) {
            gamebtn |= INPUT_GAMEBTN_UP;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_down)) {
            gamebtn |= INPUT_GAMEBTN_DOWN;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_left)) {
            gamebtn |= INPUT_GAMEBTN_LEFT;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_right)) {
            gamebtn |= INPUT_GAMEBTN_RIGHT;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_start)) {
            gamebtn |= INPUT_GAMEBTN_START;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_view_chg)) {
            gamebtn |= INPUT_GAMEBTN_VIEW_CHANGE;
        }
    }

    *gamebtn_out = gamebtn;
}

static void gamepad_jvs_read_shifter(uint8_t *gear_out)
{
    uint8_t gear = 0;
    XINPUT_STATE xi;

    assert(gear_out != NULL);

    if (gamepad_get_state(&xi)) {
        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_shift_dn)) {
            gear |= INPUT_GAMEBTN_SHIFTDN;
        }

        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_shift_up)) {
            gear |= INPUT_GAMEBTN_SHIFTUP;
        }
    }

    *gear_out = gear;
}

static void gamepad_jvs_read_system(uint8_t *sysbtn_out)
{
    uint8_t sysbtn;
    XINPUT_STATE xi;

    assert(sysbtn_out != NULL);

    sysbtn = 0;

    if (gamepad_get_state(&xi)) {
        if (gamepad_map_pressed(&xi.Gamepad, gamepad_btn_coin)) {
            sysbtn |= INPUT_SYSBTN_COIN;
        }
    }

    *sysbtn_out = sysbtn;
}

static int16_t calculate_norm_steering(int16_t axis, uint16_t deadzone, bool linear_steering, int exponent) {
    /* Guard against axis == 0: norm_axis below would be 0/0 = NaN, and
       (int16_t)NaN is undefined behavior. The stick is centered anyway. */
    if (axis == 0) {
        return 0;
    }

    float magnitude = sqrt(axis*axis);
    float norm_axis = axis / magnitude;  /* direction sign: -1.0 or +1.0 */
    float norm_magnitude = 0.0;

    if (magnitude > deadzone)
    {
        if (magnitude > max_stick_value) magnitude = max_stick_value;
        magnitude -= deadzone;
        norm_magnitude = magnitude / (max_stick_value - deadzone);
    } else
    {
        norm_magnitude = 0.0;
    }

    /* Choose the response curve exponent. linear_steering keeps the legacy
       linear mapping (exponent 1) for backward compatibility; otherwise the
       configurable exponent applies. A higher exponent gives a flatter center
       (less sensitive around neutral, easier to hold a straight line) and a
       steeper edge, more like a real steering wheel. */
    float exp;
    if (linear_steering) {
        exp = 1.0f;
    } else {
        exp = (float)exponent;
        if (exp < 1.0f) exp = 1.0f;  /* safety clamp against bad config */
    }

    return (int16_t)(norm_axis * powf(norm_magnitude, exp) * max_wheel_value);
}

static void gamepad_jvs_read_analogs(struct input_analog_state *out)
{
    XINPUT_STATE xi;
    uint16_t left;
    uint16_t right;

    assert(out != NULL);

    if (!gamepad_get_state(&xi)) {
        return;
    }

    left = xi.Gamepad.sThumbLX;
    right = xi.Gamepad.sThumbRX;
    
    // normalize the steering axis
    left = calculate_norm_steering(left, Config.xinput.leftStickDeadzone, Config.xinput.linearSteering, Config.xinput.steeringExponent);
    right = calculate_norm_steering(right, Config.xinput.rightStickDeadzone, Config.xinput.linearSteering, Config.xinput.steeringExponent);

    if (Config.xinput.singleStickSteering) {
        out->wheel = left;
    } else {
        out->wheel = (left + right) / 2;
    }

    out->accel = gamepad_read_axis(&xi.Gamepad, &gamepad_accel_map);
    out->brake = gamepad_read_axis(&xi.Gamepad, &gamepad_brake_map);
}


static volatile LONG gamepad_ffb_closed;

static void gamepad_ffb_release(void)
{
    XINPUT_VIBRATION vibration;

    if (InterlockedExchange(&gamepad_ffb_closed, 1))
        return;
    memset(&vibration, 0, sizeof(vibration));
    XInputSetState(gamepad_device_index, &vibration);
}

static BOOL WINAPI gamepad_console_ctrl(DWORD type)
{
    (void)type;
    gamepad_ffb_release();
    return FALSE;
}

static void gamepad_ffb_init(void) {
    atexit(gamepad_ffb_release);
    SetConsoleCtrlHandler(gamepad_console_ctrl, TRUE);
}

static void gamepad_ffb_toggle(bool active) {
    XINPUT_VIBRATION vibration;

    memset(&vibration, 0, sizeof(vibration));

    XInputSetState(gamepad_device_index, &vibration);
}

static void gamepad_ffb_constant_force(uint8_t direction, uint8_t force) {
    return;
}

static void gamepad_ffb_rumble(uint8_t period, uint8_t force) {
    XINPUT_VIBRATION vibration;

    if (gamepad_ffb_closed)
        return;
    uint16_t strength = force * 516 * (Config.ffb.rumbleStrength / 100.0f);

    memset(&vibration, 0, sizeof(vibration));
    vibration.wLeftMotorSpeed = strength;
    vibration.wRightMotorSpeed = strength;

    XInputSetState(gamepad_device_index, &vibration);
}

static void gamepad_ffb_damper(uint8_t force) {
    return;
}

uint32_t gamepad_button_mask(const char *spec, const char *key)
{
    return gamepad_parse_button_map(spec, key);
}

bool gamepad_button_held(uint32_t mask)
{
    XINPUT_STATE xi;

    return mask != 0 && gamepad_get_state(&xi) && gamepad_map_pressed(&xi.Gamepad, mask);
}
