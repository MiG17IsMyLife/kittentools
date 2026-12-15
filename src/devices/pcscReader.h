#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Not thread-safe: one thread uses a reader. */

enum {
    PCSC_CARD_ID_MAX = 10,
};

typedef enum {
    PCSC_CARD_ISO14443A,
    PCSC_CARD_FELICA,
    PCSC_CARD_OTHER,
} PcscCardStandard;

typedef struct {
    PcscCardStandard standard;
    uint16_t cardName; /* PC/SC Part 3 card name from the ATR, 0 when the ATR has none */
    uint8_t idSize;
    uint8_t id[PCSC_CARD_ID_MAX]; /* UID, or IDm for FeliCa */
} PcscCard;

typedef enum {
    PCSC_DONE,
    PCSC_REFUSED,
    PCSC_NO_CARD, /* also when the reader did not answer */
} PcscResult;

typedef struct PcscReader PcscReader;

/* An empty name takes the first reader. Returns why it cannot be used, or NULL. */
const char *pcsc_reader_open(const char *name, PcscReader **reader);
void pcsc_reader_close(PcscReader *reader);
const char *pcsc_reader_name(const PcscReader *reader);

bool pcsc_reader_card(PcscReader *reader, PcscCard *card);
/* A Mifare card that failed an authentication answers nothing until this. */
void pcsc_reader_reselect(PcscReader *reader);

/* data holds the reply without the status word 90 00. */
PcscResult pcsc_reader_transmit(PcscReader *reader, const uint8_t *command, size_t size, uint8_t *data,
                                size_t capacity, size_t *dataSize);

/* PC/SC gives no ATQA or SAK. False when the SAK of the card name is not known. */
bool pcsc_type_a_answers(const PcscCard *card, uint8_t atqa[2], uint8_t *sak);
