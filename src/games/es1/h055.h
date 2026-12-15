#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    H055_MIFARE_UID_SIZE = 4,
    H055_DOUBLE_UID_SIZE = 7,
    H055_FELICA_IDM_SIZE = 8,
    H055_UID_MAX = H055_FELICA_IDM_SIZE,
    H055_FELICA_FRAME_MAX = 255,
    H055_MIFARE_BLOCK_SIZE = 16,
    H055_MIFARE_SECTOR_BLOCKS = 4,
    H055_MIFARE_KEY_SIZE = 6,
};

typedef enum {
    H055_MAIN_READER,
    H055_DISPENSER_READER,
} H055ReaderPlace;

typedef enum {
    H055_TYPE_A_CARD,
    H055_FELICA_CARD,
} H055CardKind;

/* A FeliCa card is always relayed; uid holds its IDm. */
typedef struct {
    H055CardKind kind;
    uint8_t sensRes[2];
    uint8_t selRes;
    uint8_t uidSize;
    uint8_t uid[H055_UID_MAX];
    bool relayed;
    uint8_t sector0[H055_MIFARE_SECTOR_BLOCKS][H055_MIFARE_BLOCK_SIZE];
} H055Card;

typedef enum {
    H055_CARD_DONE,
    H055_CARD_REFUSED,
    H055_CARD_GONE,
} H055CardAnswer;

typedef struct {
    H055CardAnswer (*authenticate)(H055ReaderPlace reader, bool keyB, uint8_t block,
                                   const uint8_t key[H055_MIFARE_KEY_SIZE]);
    H055CardAnswer (*read)(H055ReaderPlace reader, uint8_t block, uint8_t data[H055_MIFARE_BLOCK_SIZE]);
    /* A FeliCa command and its response, each starting with its length byte. */
    H055CardAnswer (*felica)(H055ReaderPlace reader, const uint8_t *command, uint8_t commandSize,
                             uint8_t response[H055_FELICA_FRAME_MAX], uint8_t *responseSize);
} H055CardRelay;

typedef bool (*H055CardSource)(H055ReaderPlace reader, H055Card *card);

void h055_attach(bool includeMainReader, bool includeDispenserReader);
void h055_set_card_source(H055CardSource source);
void h055_set_card_relay(const H055CardRelay *relay);
