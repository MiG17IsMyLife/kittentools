#pragma once

#include <stdbool.h>

/* The Banapassport cards of kitten/cards on the cabinet's devices:
 * - the card of [wmmt4] card_file is on the main reader while the card key
 *   or button is held;
 * - the card dispenser issues new cards as the next numbered card file. */
void wmmt4_card_reader_init(void);
/* Called by the input code with the state of the card key and buttons. */
void wmmt4_card_reader_hold(bool held);
