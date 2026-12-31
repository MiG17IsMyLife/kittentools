#include "segaapi_driver_files.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

extern char g_ElfName[];

/* disk9 is next to the folder of the game's ELF, or inside it. */
bool segaapiFindDriverFile(const char *name, char *path, size_t size)
{
    static const char *const parents[] = {"../", ""};
    size_t folder = strlen(g_ElfName);

    while (folder > 0 && g_ElfName[folder - 1] != '/' && g_ElfName[folder - 1] != '\\')
        folder--;
    for (size_t i = 0; i < sizeof(parents) / sizeof(parents[0]); i++)
    {
        int length = snprintf(path, size, "%.*s%s" SEGAAPI_DRIVER_DIR "%s", (int)folder, g_ElfName, parents[i], name);
        if (length > 0 && (size_t)length < size && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
            return true;
    }
    return false;
}
