#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "wmmt4Input.h"
#include "wmmt4CardReader.h"
#include "wmmt4Config.h"
#include "wmmt4Ffb.h"
#include "wmmt4Str400.h"
#include "../es1Jvs.h"
#include "../str3.h"
#include "config/config.h"
#include "devices/namcoCardReader.h"
#include "input/wheel.h"
#include "input/gamepad.h"

enum {
    TEST = 0x80,
    SERVICE = 1 << 14,
    TEST_UP = 1 << 13,
    TEST_DOWN = 1 << 12,
    TEST_ENTER = 1 << 9,
    TERMINAL_DONGLE = 1 << 8,
    VIEW_CHANGE = 1 << 1,
    INTRUDE = 1,
    MOTOR_RELAY = 0x80,
    PEDAL_TRAVEL = 320 << 6,
    /* Default WMMT4 JP calibration values from Setting.lua. */
    STEERING_CENTER = 0x5800,
    ACCELERATOR_REST = 0x5a40,
    BRAKE_REST = 0x5c40,
};

static const struct input_backend *backend;
static bool directInput;
static uint32_t intrudeButton;
static uint32_t cardButton;
static uint32_t tuningCardButton;
static bool tuningCardHeld;
static unsigned int sequentialGear;
static uint8_t previousShift;
static bool coinHeld;
static bool testHeld;
static bool testSwitchOn;

static void reset_jvs(void)
{
    wmmt4_str400_reset();
    if (!wmmt4_is_terminal())
        str3_set_motor_power(false);
}

static void write_outputs(uint32_t state)
{
    if (!wmmt4_is_terminal())
        str3_set_motor_power((state & MOTOR_RELAY) != 0);
}

static bool key_down(int key)
{
    return key > 0 && key <= 255 && (GetAsyncKeyState(key) & 0x8000) != 0;
}

static bool wheel_button(const uint8_t buttons[128], int number)
{
    return number >= 1 && number <= 128 && (buttons[number - 1] & 0x80);
}

static uint16_t read_gear_switches(uint8_t shift)
{
    /* Neutral, then first to sixth. Third and fourth share the center gate and only close the upper or
     * lower switch. */
    static const uint16_t gears[] = {0, 0xA0, 0x60, 0x80, 0x40, 0x90, 0x50};
    uint8_t pressed = shift & ~previousShift;
    previousShift = shift;
    if ((pressed & INPUT_GAMEBTN_SHIFTUP) && sequentialGear + 1 < sizeof(gears) / sizeof(gears[0]))
        sequentialGear++;
    if ((pressed & INPUT_GAMEBTN_SHIFTDN) && sequentialGear > 0)
        sequentialGear--;
    return gears[sequentialGear];
}

/* The shifter, the view change button and the intrude button exist only on the drive cabinet. */
static uint16_t read_drive_switches(uint8_t buttons, uint8_t shift, const uint8_t wheelButtons[128])
{
    uint16_t switches = read_gear_switches(shift);
    if (buttons & INPUT_GAMEBTN_VIEW_CHANGE)
        switches |= VIEW_CHANGE;
    if ((intrudeButton && gamepad_button_held(intrudeButton)) ||
        wheel_button(wheelButtons, Wmmt4Config.dinput_intrude) || key_down(Wmmt4Config.intrude_key))
        switches |= INTRUDE;
    return switches;
}

/* The Banapassport card is held over the reader for as long as its binding is held. The terminal's
 * tuning card is pushed into its reader once per press. Neither is a JVS switch: the readers are
 * devices of their own. */
static void read_card_bindings(const uint8_t wheelButtons[128])
{
    uint8_t shifterButtons[128] = {0};
    if (directInput && (Wmmt4Config.dinput_shifter_card || Wmmt4Config.dinput_shifter_tuning_card))
        wheel_read_shifter_buttons(shifterButtons);

    wmmt4_card_reader_hold((cardButton && gamepad_button_held(cardButton)) ||
                           wheel_button(wheelButtons, Wmmt4Config.dinput_card) ||
                           wheel_button(shifterButtons, Wmmt4Config.dinput_shifter_card) ||
                           key_down(Wmmt4Config.card_key));

    /* Only the terminal has the tuning card reader. */
    if (!wmmt4_is_terminal())
        return;
    bool tuningCard = (tuningCardButton && gamepad_button_held(tuningCardButton)) ||
                      wheel_button(wheelButtons, Wmmt4Config.dinput_tuning_card) ||
                      wheel_button(shifterButtons, Wmmt4Config.dinput_shifter_tuning_card) ||
                      key_down(Wmmt4Config.tuning_card_key);
    if (tuningCard && !tuningCardHeld)
        namcoCardReaderRequestInsert();
    tuningCardHeld = tuningCard;
}

/* The test, service, menu and coin switches are read the same way on the drive cabinet and on the
 * terminal. That the terminal reads them from the same JVS bits as the drive is a guess (推測): it is
 * the same program and the same I/O board, but the terminal's bits were not traced. */
static void read_switches(struct io3_switch_state *state)
{
    uint8_t buttons = 0;
    uint8_t shift = 0;
    uint8_t wheelButtons[128] = {0};
    if (backend) {
        backend->jvs_read_buttons(&buttons);
        backend->jvs_read_shifter(&shift);
        if (directInput && (Wmmt4Config.dinput_test || Wmmt4Config.dinput_service || Wmmt4Config.dinput_intrude ||
                            Wmmt4Config.dinput_card || Wmmt4Config.dinput_tuning_card))
            wheel_read_buttons(wheelButtons);
    }

    if (wmmt4_is_terminal())
        state->p1 = TERMINAL_DONGLE;
    else
        state->p1 = read_drive_switches(buttons, shift, wheelButtons);
    if (buttons & INPUT_GAMEBTN_START)
        state->p1 |= TEST_ENTER;
    if (buttons & INPUT_GAMEBTN_UP)
        state->p1 |= TEST_UP;
    if (buttons & INPUT_GAMEBTN_DOWN)
        state->p1 |= TEST_DOWN;
    if (wheel_button(wheelButtons, Wmmt4Config.dinput_service) || key_down(Wmmt4Config.service_key))
        state->p1 |= SERVICE;
    /* The cabinet has a latching test switch. Toggle it once per press. */
    bool testPressed = wheel_button(wheelButtons, Wmmt4Config.dinput_test) || key_down(Wmmt4Config.test_key);
    if (testPressed && !testHeld)
        testSwitchOn = !testSwitchOn;
    testHeld = testPressed;
    state->system = testSwitchOn ? TEST : 0;

    read_card_bindings(wheelButtons);
}

static uint16_t pedal_travel(uint16_t axis)
{
    /* The shared XInput backend expands its 8-bit triggers by shifting. */
    return axis >= 0xff00 ? PEDAL_TRAVEL : (uint32_t)axis * PEDAL_TRAVEL / 0xff00;
}

static void read_analogs(uint16_t *analogs, uint8_t count)
{
    /* The terminal has no steering wheel and no pedals. */
    struct input_analog_state state = {0};
    if (backend && !wmmt4_is_terminal())
        backend->jvs_read_analogs(&state);

    int scale = Wmmt4Config.steering_range;
    if (scale < 0)
        scale = 0;
    if (scale > 128)
        scale = 128;
    if (count >= 1) {
        int steering = STEERING_CENTER + (state.wheel * scale) / 128;
        analogs[0] = steering > 0 ? steering : 0;
    }
    if (count >= 2)
        analogs[1] = ACCELERATOR_REST + pedal_travel((uint16_t)state.accel);
    if (count >= 3)
        analogs[2] = BRAKE_REST + pedal_travel((uint16_t)state.brake);
}

static void read_coins(uint8_t slot, uint16_t *count)
{
    if (slot != 0)
        return;

    uint8_t system = 0;
    if (backend && backend->jvs_read_system)
        backend->jvs_read_system(&system);
    bool pressed = (system & INPUT_SYSBTN_COIN) || key_down(Wmmt4Config.coin_key);
    uint16_t *counter = &getJVSIO()->state.coinCount[slot];
    if (pressed && !coinHeld && *counter < 0x3fff)
        ++*counter;
    coinHeld = pressed;
    *count = *counter;
}

/* The input backends use the same runtime configuration as the other games. */
static void configure_gamepad(void)
{
    Config.xinput.deviceIndex = Wmmt4Config.xinput_device;
    Config.xinput.start = Wmmt4Config.xinput_menu_enter;
    Config.xinput.up = Wmmt4Config.xinput_menu_up;
    Config.xinput.down = Wmmt4Config.xinput_menu_down;
    Config.xinput.viewChg = Wmmt4Config.xinput_view_change;
    Config.xinput.shiftDn = Wmmt4Config.xinput_shift_down;
    Config.xinput.shiftUp = Wmmt4Config.xinput_shift_up;
    Config.xinput.accel = Wmmt4Config.xinput_accel;
    Config.xinput.brake = Wmmt4Config.xinput_brake;
    Config.xinput.coin = Wmmt4Config.xinput_coin;
    Config.xinput.singleStickSteering = Wmmt4Config.xinput_single_stick_steering;
    Config.xinput.linearSteering = Wmmt4Config.xinput_linear_steering;
    Config.xinput.steeringExponent = Wmmt4Config.xinput_steering_exponent;
    Config.xinput.leftStickDeadzone = Wmmt4Config.xinput_left_deadzone;
    Config.xinput.rightStickDeadzone = Wmmt4Config.xinput_right_deadzone;
}

static void configure_wheel(void)
{
    Config.dinput.deviceName = Wmmt4Config.dinput_wheel;
    Config.dinput.pedalsName = Wmmt4Config.dinput_pedals;
    Config.dinput.shifterName = Wmmt4Config.dinput_shifter;
    Config.dinput.accelAxis = Wmmt4Config.dinput_accel_axis;
    Config.dinput.brakeAxis = Wmmt4Config.dinput_brake_axis;
    Config.dinput.reverseAccelAxis = Wmmt4Config.dinput_reverse_accel_axis;
    Config.dinput.reverseBrakeAxis = Wmmt4Config.dinput_reverse_brake_axis;
    Config.dinput.start = Wmmt4Config.dinput_menu_enter;
    Config.dinput.up = Wmmt4Config.dinput_menu_up;
    Config.dinput.down = Wmmt4Config.dinput_menu_down;
    Config.dinput.viewChg = Wmmt4Config.dinput_view_change;
    Config.dinput.shiftDn = Wmmt4Config.dinput_shift_down;
    Config.dinput.shiftUp = Wmmt4Config.dinput_shift_up;
    Config.dinput.coin = Wmmt4Config.dinput_coin;
}

/* The drive cabinet and the terminal use the same controller settings. Force feedback belongs to the
 * drive cabinet only. */
static void init_controller(void)
{
    /* The generated INI documents 2 for DirectInput. Older ES1 configs used 0. */
    bool drive = !wmmt4_is_terminal();
    directInput = Wmmt4Config.input_mode == 2 || Wmmt4Config.input_mode == INPUT_DINPUT;
    if (directInput) {
        configure_wheel();
        if (SUCCEEDED(wheel_init(&backend, drive && wmmt4_ffb_enabled())) && drive)
            wmmt4_ffb_init();
    } else {
        configure_gamepad();
        gamepad_init(&backend);
        intrudeButton = gamepad_button_mask(Wmmt4Config.xinput_intrude, "[wmmt4] xinput_intrude");
        cardButton = gamepad_button_mask(Wmmt4Config.xinput_card, "[wmmt4] xinput_card");
        tuningCardButton = gamepad_button_mask(Wmmt4Config.xinput_tuning_card, "[wmmt4] xinput_tuning_card");
    }
}

void wmmt4_input_init(void)
{
    static JVS_OPS inputs = {
        .reset = reset_jvs,
        .write_gpio = write_outputs,
        .read_switches = read_switches,
        .read_analogs = read_analogs,
        .read_coin_counter = read_coins,
        .serial_write = wmmt4_str400_write,
        .serial_read = wmmt4_str400_read,
    };
    init_controller();
    es1_jvs_attach(&inputs);
}
