#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    STR3_NEUTRAL_TORQUE = 0x1ff,
    STR3_TORQUE_MASK = 0x3ff,
    STR3_COEFFICIENT_MAX = 0x7f,
};

typedef struct {
    uint16_t torque;
    uint8_t spring;
    uint8_t viscosity;
    int8_t reflect;
} Str3Forces;

/* NULL signals that effects must stop, including on a serial close. */
typedef void (*Str3ForceSink)(const Str3Forces *forces);

void str3_attach(void);
void str3_set_motor_power(bool powered);
void str3_set_force_sink(Str3ForceSink sink);
