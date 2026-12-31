#ifndef SEGAAPI_DRIVER_FILES_H
#define SEGAAPI_DRIVER_FILES_H

#include <stdbool.h>
#include <stddef.h>

#define SEGAAPI_DRIVER_DIR "disk9/ssound/2.6.10_mvl40a/kernel/drivers/ssound/"

/* Finds a module of the sound board's driver on the game's disk9. */
bool segaapiFindDriverFile(const char *name, char *path, size_t size);

#endif
