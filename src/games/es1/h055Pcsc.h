#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "h055.h"

/* Used only by the thread that talks to the H055. */

/* Called before the game talks to a newly shown Type A card. */
typedef void (*H055PcscNewCard)(const H055Card *card);

/* An empty name takes the first reader. */
void h055_pcsc_attach(const char *readerName, H055PcscNewCard newCard);

bool h055_pcsc_card(H055Card *card);

H055CardAnswer h055_pcsc_authenticate(bool keyB, uint8_t block, const uint8_t key[H055_MIFARE_KEY_SIZE]);
H055CardAnswer h055_pcsc_read(uint8_t block, uint8_t data[H055_MIFARE_BLOCK_SIZE]);
void h055_pcsc_reselect(void);
