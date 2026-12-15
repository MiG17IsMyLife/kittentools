#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pcscReader.h"

enum {
    PCSC_MIFARE_KEY_SIZE = 6,
    PCSC_MIFARE_BLOCK_SIZE = 16,
};

/* Mifare Classic through the storage card commands of PC/SC Part 3. */
PcscResult pcsc_mifare_authenticate(PcscReader *reader, bool keyB, uint8_t block,
                                    const uint8_t key[PCSC_MIFARE_KEY_SIZE]);
PcscResult pcsc_mifare_read(PcscReader *reader, uint8_t block, uint8_t data[PCSC_MIFARE_BLOCK_SIZE]);
