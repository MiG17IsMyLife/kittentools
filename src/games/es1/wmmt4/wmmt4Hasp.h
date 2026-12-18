#pragma once

#include <stdbool.h>
#include "wmmt4Version.h"

enum { WMMT4_HASP_SERIAL_DIGITS = 12 };

/* The hook addresses apply to WMMT4. */
void wmmt4_hasp_install(const wmmt4Version *version);
const char *wmmt4_hasp_serial(bool terminal);
