#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "pcscMifare.h"

#include <string.h>

PcscResult pcsc_mifare_authenticate(PcscReader *reader, bool keyB, uint8_t block,
                                    const uint8_t key[PCSC_MIFARE_KEY_SIZE])
{
    uint8_t loadKey[5 + PCSC_MIFARE_KEY_SIZE] = {0xff, 0x82, 0x00, 0x00, PCSC_MIFARE_KEY_SIZE};
    memcpy(loadKey + 5, key, PCSC_MIFARE_KEY_SIZE);
    PcscResult result = pcsc_reader_transmit(reader, loadKey, sizeof(loadKey), NULL, 0, NULL);
    SecureZeroMemory(loadKey, sizeof(loadKey));
    if (result != PCSC_DONE)
        return result;
    const uint8_t authenticate[] = {0xff, 0x86, 0x00, 0x00, 0x05, 0x01, 0x00, block, keyB ? 0x61 : 0x60, 0x00};
    return pcsc_reader_transmit(reader, authenticate, sizeof(authenticate), NULL, 0, NULL);
}

PcscResult pcsc_mifare_read(PcscReader *reader, uint8_t block, uint8_t data[PCSC_MIFARE_BLOCK_SIZE])
{
    const uint8_t read[] = {0xff, 0xb0, 0x00, block, PCSC_MIFARE_BLOCK_SIZE};
    uint8_t reply[PCSC_MIFARE_BLOCK_SIZE];
    size_t size = 0;
    PcscResult result = pcsc_reader_transmit(reader, read, sizeof(read), reply, sizeof(reply), &size);
    if (result == PCSC_DONE && size != PCSC_MIFARE_BLOCK_SIZE)
        result = PCSC_REFUSED;
    if (result == PCSC_DONE)
        memcpy(data, reply, PCSC_MIFARE_BLOCK_SIZE);
    SecureZeroMemory(reply, sizeof(reply));
    return result;
}
