#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <MinHook.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "wmmt4Hasp.h"
#include "wmmt4Config.h"
#include "wmmt4Version.h"
#include "log/log.h"

enum
{
    HASP_OK = 0,
    HASP_MEM_RANGE = 1,
    HASP_TOO_MANY_SESSIONS = 4,
    HASP_INV_HND = 9,
    HASP_INV_FILEID = 10,
    HASP_INV_VENDOR_CODE = 22,
    HASP_FEATURE_NOT_FOUND = 31,
    HASP_INV_PARAMETER = 501,
    HASP_MAIN_FILE = 0xfff0,
    HASP_IMAGE_SIZE = 3392,
    HASP_SYSTEM_OFFSET = HASP_IMAGE_SIZE - 64,
    HASP_MAX_SESSIONS = 32,
};

static const uint32_t wmmt4Feature = UINT32_C(0xffff4800);

static SRWLOCK haspLock = SRWLOCK_INIT;
static uint8_t haspMemory[HASP_IMAGE_SIZE];
static uint32_t openSessions;
static char driveSerial[WMMT4_HASP_SERIAL_DIGITS + 1];
static char terminalSerial[WMMT4_HASP_SERIAL_DIGITS + 1];

static void read_serial(const char *text, const char *fallback, const char *key,
                        char serial[WMMT4_HASP_SERIAL_DIGITS + 1])
{
    static const char digits[] = "0123456789";
    size_t first = strspn(text, digits);
    if (first == WMMT4_HASP_SERIAL_DIGITS && text[first] == '\0' && text[5] == fallback[5]) {
        memcpy(serial, text, WMMT4_HASP_SERIAL_DIGITS);
        return;
    }

    if (first != 6 || text[5] != fallback[5] || text[6] != '-' ||
        strlen(text + 7) != 6 || strspn(text + 7, digits) != 6) {
        log_warn(plfBoot, "WMMT4: invalid [wmmt4] %s for this cabinet role; using %s", key, fallback);
        text = fallback;
    }
    memcpy(serial, text, 6);
    memcpy(serial + 6, text + 7, 6);
}

const char *wmmt4_hasp_serial(bool terminal)
{
    return terminal ? terminalSerial : driveSerial;
}

static void write_be32(uint8_t *destination, uint32_t number)
{
    uint32_t bigEndian = htonl(number);
    memcpy(destination, &bigEndian, sizeof(bigEndian));
}

static void checksum_record(uint8_t *record)
{
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < 12; ++index)
    {
        crc ^= (uint32_t)record[index] << 24;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc >> 31) * UINT32_C(0x04c11db7));
    }
    write_be32(record + 12, crc);
}

/* The title's memory map and API entry points are documented by PacLoader's
 * ES1 WMMT4 module at revision 33537410. The image below is constructed for
 * the local cabinet, with a synthetic serial and plaintext records. */
static void init_image(void)
{
    haspMemory[0] = 1;
    write_be32(haspMemory + 4, 5);
    checksum_record(haspMemory);

    uint8_t *points = haspMemory + 16;
    write_be32(points, 1);
    write_be32(points + 4, 9999);
    write_be32(points + 8, 1);
    checksum_record(points);
    memcpy(points + 16, points, 16);

    uint8_t *system = haspMemory + HASP_SYSTEM_OFFSET;
    memcpy(system, wmmt4_hasp_serial(wmmt4_is_terminal()), WMMT4_HASP_SERIAL_DIGITS);
    uint8_t sum = 0;
    for (size_t index = 0; index < 62; ++index)
        sum += system[index];
    system[62] = sum;
    system[63] = sum ^ UINT8_MAX;
}

static uint32_t session_bit(uint32_t handle)
{
    return handle > 0 && handle <= HASP_MAX_SESSIONS ? 1u << (handle - 1) : 0;
}

static int hasp_login(uint32_t feature, const void *vendor, uint32_t *handle)
{
    log_debug(plfBoot, "HASP probe feature %#x", feature);
    if (!handle)
        return HASP_INV_PARAMETER;
    *handle = 0;
    if (!vendor)
        return HASP_INV_VENDOR_CODE;
    if (feature != wmmt4Feature)
        return HASP_FEATURE_NOT_FOUND;
    AcquireSRWLockExclusive(&haspLock);
    uint32_t slot = 1;
    while (slot <= HASP_MAX_SESSIONS && (openSessions & session_bit(slot)))
        ++slot;
    uint32_t bit = session_bit(slot);
    openSessions |= bit;
    ReleaseSRWLockExclusive(&haspLock);
    *handle = bit ? slot : 0;
    return bit ? HASP_OK : HASP_TOO_MANY_SESSIONS;
}

static int hasp_logout(uint32_t handle)
{
    AcquireSRWLockExclusive(&haspLock);
    uint32_t bit = session_bit(handle);
    bool active = (openSessions & bit) != 0;
    openSessions &= ~bit;
    ReleaseSRWLockExclusive(&haspLock);
    return active ? HASP_OK : HASP_INV_HND;
}

static bool hasp_is_open(uint32_t handle)
{
    AcquireSRWLockShared(&haspLock);
    bool active = (openSessions & session_bit(handle)) != 0;
    ReleaseSRWLockShared(&haspLock);
    return active;
}

static int hasp_decrypt(uint32_t handle, void *data, uint32_t length)
{
    if (!hasp_is_open(handle))
        return HASP_INV_HND;
    /* The virtual device provides records in the game's plaintext format. */
    return data || !length ? HASP_OK : HASP_INV_PARAMETER;
}

static int hasp_get_size(uint32_t handle, uint32_t file, uint32_t *size)
{
    if (!hasp_is_open(handle))
        return HASP_INV_HND;
    if (file != HASP_MAIN_FILE)
        return HASP_INV_FILEID;
    if (!size)
        return HASP_INV_PARAMETER;
    *size = sizeof(haspMemory);
    return HASP_OK;
}

static bool valid_transfer(uint32_t offset, uint32_t length, const void *data)
{
    return offset <= sizeof(haspMemory) && length <= sizeof(haspMemory) - offset && (data || !length);
}

static int hasp_read(uint32_t handle, uint32_t file, uint32_t offset, uint32_t length, void *data)
{
    if (file != HASP_MAIN_FILE)
        return HASP_INV_FILEID;
    if (!valid_transfer(offset, length, data))
        return HASP_MEM_RANGE;
    AcquireSRWLockShared(&haspLock);
    bool active = (openSessions & session_bit(handle)) != 0;
    if (active && length)
        memcpy(data, haspMemory + offset, length);
    ReleaseSRWLockShared(&haspLock);
    return active ? HASP_OK : HASP_INV_HND;
}

static int hasp_write(uint32_t handle, uint32_t file, uint32_t offset, uint32_t length, const void *data)
{
    if (file != HASP_MAIN_FILE)
        return HASP_INV_FILEID;
    if (!valid_transfer(offset, length, data))
        return HASP_MEM_RANGE;
    AcquireSRWLockExclusive(&haspLock);
    bool active = (openSessions & session_bit(handle)) != 0;
    if (active && length)
        memcpy(haspMemory + offset, data, length);
    ReleaseSRWLockExclusive(&haspLock);
    return active ? HASP_OK : HASP_INV_HND;
}

void wmmt4_hasp_install(const wmmt4Version *version)
{
    read_serial(Wmmt4Config.hasp_drive_serial, WMMT4_DEFAULT_DRIVE_SERIAL, "hasp_drive_serial", driveSerial);
    read_serial(Wmmt4Config.hasp_terminal_serial, WMMT4_DEFAULT_TERMINAL_SERIAL, "hasp_terminal_serial", terminalSerial);

    if (version->client != WMMT4_JPN && version->client != WMMT4_CHN)
        return;
    
    const bool isJP = version->client == WMMT4_JPN;
    const uintptr_t HASP_LOGIN_ADDRESS = isJP ? 0x08921fd0 : 0x08922060;
    const uintptr_t HASP_LOGOUT_ADDRESS = isJP ? 0x089281f4 : 0x08928284;
    const uintptr_t HASP_DECRYPT_ADDRESS = isJP ? 0x08922248 : 0x089222D8;
    const uintptr_t HASP_GETSIZE_ADDRESS = isJP ? 0x08922f60 : 0x08922FF0;
    const uintptr_t HASP_READ_ADDRESS = isJP ? 0x08922dc8 : 0x08922E58;
    const uintptr_t HASP_WRITE_ADDRESS = isJP ? 0x08922e94 : 0x08922F24;

    const struct
    {
        uintptr_t address;
        void *replacement;
        const char *name;
        uint8_t instructions[16];
    } hooks[] = {
        {HASP_LOGIN_ADDRESS, hasp_login, "hasp_login",
         {0x83, 0xec, 0x14, 0x56, 0x53, 0x8b, 0x74, 0x24, 0x20, 0x83, 0xc4, 0xf4, 0x68, 0xa0, 0x43, 0xd2}},
        {HASP_LOGOUT_ADDRESS, hasp_logout, "hasp_logout",
         {0x83, 0xec, 0x0c, 0x55, 0x57, 0x56, 0x53, 0x8b, 0x5c, 0x24, 0x20, 0x89, 0xde, 0x0f, 0xb7, 0xf6}},
        {HASP_DECRYPT_ADDRESS, hasp_decrypt, "hasp_decrypt",
         {0x83, 0xec, 0x14, 0x56, 0x53, 0x8b, 0x74, 0x24, 0x28, 0x83, 0xc4, 0xf4, 0x68, 0xcb, 0x44, 0xd2}},
        {HASP_GETSIZE_ADDRESS, hasp_get_size, "hasp_get_size",
         {0x83, 0xec, 0x18, 0x53, 0x8b, 0x5c, 0x24, 0x20, 0x83, 0xc4, 0xf4, 0x68, 0x4b, 0x4b, 0xd2, 0x08}},
        {HASP_READ_ADDRESS, hasp_read, "hasp_read",
         {0x83, 0xec, 0x18, 0x53, 0x8b, 0x5c, 0x24, 0x20, 0x83, 0xc4, 0xf4, 0x68, 0xed, 0x4a, 0xd2, 0x08}},
        {HASP_WRITE_ADDRESS, hasp_write, "hasp_write",
         {0x83, 0xec, 0x18, 0x53, 0x8b, 0x5c, 0x24, 0x20, 0x83, 0xc4, 0xf4, 0x68, 0x1b, 0x4b, 0xd2, 0x08}},
    };
    const size_t count = sizeof(hooks) / sizeof(hooks[0]);
    for (size_t index = 0; index < count; ++index)
    {
        const void *target = (const void *)hooks[index].address;
        size_t length = sizeof(hooks[index].instructions);
        MEMORY_BASIC_INFORMATION mapping;
        if (!VirtualQuery(target, &mapping, sizeof(mapping)) || mapping.State != MEM_COMMIT ||
            (mapping.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            mapping.RegionSize - (hooks[index].address - (uintptr_t)mapping.BaseAddress) < length /*||
            memcmp(target, hooks[index].instructions, length) != 0*/)
        {
            log_error(plfBoot, "WMMT4: unsupported HASP entry point %s", hooks[index].name);
            return;
        }
    }

    init_image();
    for (size_t index = 0; index < count; ++index)
    {
        MH_STATUS result = MH_CreateHook((void *)hooks[index].address, hooks[index].replacement, NULL);
        if (result != MH_OK)
        {
            log_error(plfBoot, "WMMT4: cannot hook %s (%s)", hooks[index].name, MH_StatusToString(result));
            while (index > 0)
                MH_RemoveHook((void *)hooks[--index].address);
            return;
        }
    }
    const char *serial = wmmt4_hasp_serial(wmmt4_is_terminal());
    log_info(plfBoot, "WMMT4: virtual HASP serial %.6s-%.6s", serial, serial + 6);
}
