#pragma once

#include <stddef.h>
#include <stdint.h>

/* Blowfish, as the game's bf_* functions use it for the card's block 1. */

enum {
    WMMT4_BLOWFISH_SUBKEYS = 18,
    WMMT4_BLOWFISH_BOXES = 4,
    WMMT4_BLOWFISH_BOX_SIZE = 256,
    WMMT4_BLOWFISH_BLOCK_SIZE = 8,
};

typedef struct {
    uint32_t subkeys[WMMT4_BLOWFISH_SUBKEYS];
    uint32_t boxes[WMMT4_BLOWFISH_BOXES][WMMT4_BLOWFISH_BOX_SIZE];
} Wmmt4Blowfish;

void wmmt4_blowfish_init(Wmmt4Blowfish *cipher, const uint8_t *key, size_t keySize);

/* One block of 8 bytes, in place. The game reads each half of the block as a
 * little-endian number (found with two real cards on 2026-12-08: the check
 * byte only matches this way round). */
void wmmt4_blowfish_encrypt(const Wmmt4Blowfish *cipher, uint8_t block[WMMT4_BLOWFISH_BLOCK_SIZE]);
void wmmt4_blowfish_decrypt(const Wmmt4Blowfish *cipher, uint8_t block[WMMT4_BLOWFISH_BLOCK_SIZE]);
