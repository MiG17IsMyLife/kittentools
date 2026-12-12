#pragma once

#include <stdint.h>

/* Guest addresses on the cabinet subnet, in host byte order. */
#define WMMT4_DRIVE_IPV4 UINT32_C(0xc0a85c0b)
#define WMMT4_TERMINAL_IPV4 UINT32_C(0xc0a85c0a)

/* Keeps the cabinet link on this PC. A drive talks to a terminal emulator that runs beside it on
 * the loopback address given; KittenTools has no terminal of its own. */
void wmmt4_terminal_install(uint32_t terminalLoopback);
