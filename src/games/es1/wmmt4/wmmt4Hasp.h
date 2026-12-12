#pragma once

#include <stdbool.h>

enum { WMMT4_HASP_SERIAL_DIGITS = 12 };

/* The hook addresses apply to WMMT4 JP 1.10.18. */
void wmmt4_jp_hasp_install(void);
const char *wmmt4_hasp_serial(bool terminal);
