#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The STR400 card dispenser on the JVS serial line. */

/* What the dispenser needs from outside: time and the cards themselves.
 * Without it the dispenser is empty. */
typedef struct {
    uint64_t (*milliseconds)(void);
    /* Are there cards in the stacker? */
    bool (*has_cards)(void);
    /* Take the next card from the stacker. False when no card can be made. */
    bool (*take_card)(void);
    /* The card taken last reached the dispenser's own reader. */
    void (*card_at_reader)(void);
    /* That card left the reader and went out to the player. */
    void (*card_left_reader)(void);
} Wmmt4Str400Machine;

void wmmt4_str400_attach(const Wmmt4Str400Machine *machine);
void wmmt4_str400_reset(void);
void wmmt4_str400_write(const uint8_t *bytes, size_t count);
size_t wmmt4_str400_read(uint8_t *bytes, size_t count);
