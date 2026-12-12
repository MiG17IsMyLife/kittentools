#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    H055_MIFARE_UID_SIZE = 4,
    H055_MIFARE_BLOCK_SIZE = 16,
    H055_MIFARE_SECTOR_BLOCKS = 4,
    H055_MIFARE_KEY_SIZE = 6,
};

typedef enum {
    H055_MAIN_READER,
    H055_DISPENSER_READER,
} H055ReaderPlace;

/* A Mifare Classic card with a 4-byte UID, as far as a game reads it: what
 * it answers when the reader finds it, and sector 0. Block 3 holds key A as
 * the card stores it; the reader checks it and never gives it out. */
typedef struct {
    uint8_t sensRes[2];
    uint8_t selRes;
    uint8_t uid[H055_MIFARE_UID_SIZE];
    uint8_t sector0[H055_MIFARE_SECTOR_BLOCKS][H055_MIFARE_BLOCK_SIZE];
} H055MifareCard;

/* Asked each time the game looks for a card or talks to one. Returns false
 * when no card is on that reader. Without a source no reader has a card. */
typedef bool (*H055CardSource)(H055ReaderPlace reader, H055MifareCard *card);

void h055_attach(bool includeDispenserReader);
void h055_set_card_source(H055CardSource source);
