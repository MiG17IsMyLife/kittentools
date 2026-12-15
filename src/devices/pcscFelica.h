#pragma once

#include <stddef.h>
#include <stdint.h>

#include "pcscReader.h"

enum {
    PCSC_FELICA_FRAME_MAX = 255, /* the length byte counts itself */
};

/* PC/SC 2.02 Part 3 transparent session. The command and the response start with their length byte. */
PcscResult pcsc_felica_exchange(PcscReader *reader, const uint8_t *command, size_t size,
                                uint8_t response[PCSC_FELICA_FRAME_MAX], size_t *responseSize);
