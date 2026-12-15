#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "pcscFelica.h"

#include <string.h>

/* PC/SC 2.02 Part 3, 3.2.2.1: the transparent exchange commands. */
enum {
    APDU_HEADER_SIZE = 5,
    APDU_DATA_MAX = 255,
    REPLY_MAX = 258,
    TAG_START_SESSION = 0x81,
    TAG_END_SESSION = 0x82,
    TAG_SWITCH_PROTOCOL = 0x8f,
    TAG_TRANSCEIVE = 0x95,
    TAG_GENERIC_ERROR = 0xc0,
    TAG_RESPONSE = 0x97,
    PROTOCOL_FELICA = 0x03,
    FELICA_LAYER_PART2 = 0x00,
};

static const uint8_t startSession[] = {0xff, 0xc2, 0x00, 0x00, 0x02, TAG_START_SESSION, 0x00};
static const uint8_t endSession[] = {0xff, 0xc2, 0x00, 0x00, 0x02, TAG_END_SESSION, 0x00};
static const uint8_t switchToFelica[] = {0xff, 0xc2, 0x00, 0x02, 0x04, TAG_SWITCH_PROTOCOL, 0x02, PROTOCOL_FELICA,
                                         FELICA_LAYER_PART2};
/* Timer (5F 46), in microseconds: 1 s. The CIR315 answers 64 01 (no
 * response) to every transceive without it (2026-12-15). */
static const uint8_t timer[] = {0x5f, 0x46, 0x04, 0x40, 0x42, 0x0f, 0x00};
static const uint8_t noError[] = {0x00, 0x90, 0x00};

typedef struct {
    const uint8_t *response;
    size_t responseSize;
    bool failed;
} Reply;

static size_t read_length(const uint8_t *data, size_t size, size_t *at, bool *usable)
{
    if (*at >= size) {
        *usable = false;
        return 0;
    }
    size_t length = data[(*at)++];
    if (length == 0x81) {
        if (*at >= size) {
            *usable = false;
            return 0;
        }
        length = data[(*at)++];
    } else if (length > 0x81) {
        *usable = false;
    }
    return length;
}

/* The reply is a list of BER-TLV objects. */
static bool read_reply(const uint8_t *data, size_t size, Reply *reply)
{
    *reply = (Reply){0};
    size_t at = 0;
    while (at < size) {
        unsigned tag = data[at++];
        if ((tag & 0x1f) == 0x1f) {
            if (at >= size)
                return false;
            tag = tag << 8 | data[at++];
        }
        bool usable = true;
        const size_t length = read_length(data, size, &at, &usable);
        if (!usable || length > size - at)
            return false;
        if (tag == TAG_GENERIC_ERROR && (length != sizeof(noError) || memcmp(data + at, noError, length) != 0))
            reply->failed = true;
        if (tag == TAG_RESPONSE) {
            reply->response = data + at;
            reply->responseSize = length;
        }
        at += length;
    }
    return true;
}

static PcscResult send_session_command(PcscReader *reader, const uint8_t *command, size_t size)
{
    uint8_t data[REPLY_MAX];
    size_t dataSize = 0;
    PcscResult result = pcsc_reader_transmit(reader, command, size, data, sizeof(data), &dataSize);
    Reply reply;
    if (result == PCSC_DONE && (!read_reply(data, dataSize, &reply) || reply.failed))
        result = PCSC_REFUSED;
    return result;
}

static PcscResult transceive(PcscReader *reader, const uint8_t *command, size_t size,
                             uint8_t response[PCSC_FELICA_FRAME_MAX], size_t *responseSize)
{
    uint8_t apdu[APDU_HEADER_SIZE + APDU_DATA_MAX] = {0xff, 0xc2, 0x00, 0x01};
    size_t at = APDU_HEADER_SIZE;
    if (sizeof(timer) + 3 + size > APDU_DATA_MAX)
        return PCSC_REFUSED;
    memcpy(apdu + at, timer, sizeof(timer));
    at += sizeof(timer);
    apdu[at++] = TAG_TRANSCEIVE;
    if (size >= 0x80)
        apdu[at++] = 0x81;
    apdu[at++] = (uint8_t)size;
    memcpy(apdu + at, command, size);
    at += size;
    apdu[4] = (uint8_t)(at - APDU_HEADER_SIZE);

    uint8_t data[REPLY_MAX];
    size_t dataSize = 0;
    PcscResult result = pcsc_reader_transmit(reader, apdu, at, data, sizeof(data), &dataSize);
    Reply reply;
    if (result == PCSC_DONE) {
        if (!read_reply(data, dataSize, &reply) || reply.failed || !reply.response || reply.responseSize == 0 ||
            reply.responseSize > PCSC_FELICA_FRAME_MAX) {
            result = PCSC_REFUSED;
        } else {
            memcpy(response, reply.response, reply.responseSize);
            *responseSize = reply.responseSize;
        }
    }
    SecureZeroMemory(data, sizeof(data));
    SecureZeroMemory(apdu, sizeof(apdu));
    return result;
}

PcscResult pcsc_felica_exchange(PcscReader *reader, const uint8_t *command, size_t size,
                                uint8_t response[PCSC_FELICA_FRAME_MAX], size_t *responseSize)
{
    if (size == 0 || size > PCSC_FELICA_FRAME_MAX || command[0] != size)
        return PCSC_REFUSED;
    PcscResult result = send_session_command(reader, startSession, sizeof(startSession));
    if (result == PCSC_DONE)
        result = send_session_command(reader, switchToFelica, sizeof(switchToFelica));
    if (result == PCSC_DONE)
        result = transceive(reader, command, size, response, responseSize);
    if (result != PCSC_NO_CARD)
        send_session_command(reader, endSession, sizeof(endSession));
    return result;
}
