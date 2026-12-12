#include "h055.h"

#include <errno.h>
#include <string.h>
#include <sys/types.h>

#include "devices/device.h"
#include "log/log.h"

enum {
    FRAME_HEADER_SIZE = 5,
    FRAME_OVERHEAD = FRAME_HEADER_SIZE + 2,
    MAX_PAYLOAD_SIZE = 254,
    HOST_TO_READER = 0xd4,
    READER_TO_HOST = 0xd5,
    ERROR_FRAME = 0x7f,
    /* Status bytes of the commands that talk to a card. */
    STATUS_OK = 0x00,
    RF_TIMEOUT = 0x01,
    MIFARE_AUTHENTICATION_ERROR = 0x14,
    GET_FIRMWARE_VERSION = 0x02,
    READ_REGISTER = 0x06,
    WRITE_REGISTER = 0x08,
    GET_READER_VERSION = 0x0c,
    CONTROL_READER = 0x0e,
    SET_SERIAL_BAUD_RATE = 0x10,
    SET_PARAMETERS = 0x12,
    RESET = 0x18,
    RF_CONFIGURATION = 0x32,
    IN_DATA_EXCHANGE = 0x40,
    IN_COMMUNICATE_THRU = 0x42,
    IN_DESELECT = 0x44,
    IN_LIST_PASSIVE_TARGET = 0x4a,
    IN_RELEASE = 0x52,
    IN_SELECT = 0x54,
    IN_COMMUNICATE_THRU_TIMEOUT = 0xa0,
    TYPE_A_106_KBPS = 0x00,
    CARD_TARGET = 1, /* the reader is asked for one card and numbers it 1 */
    MIFARE_AUTHENTICATE_A = 0x60,
    MIFARE_AUTHENTICATE_B = 0x61,
    MIFARE_READ = 0x30,
    MIFARE_TRAILER_BLOCK = H055_MIFARE_SECTOR_BLOCKS - 1,
};

static const uint8_t ack[] = {0x00, 0x00, 0xff, 0x00, 0xff, 0x00};

typedef struct {
    uint8_t request[FRAME_OVERHEAD + MAX_PAYLOAD_SIZE];
    size_t requestSize;
    uint8_t reply[sizeof(ack) + FRAME_OVERHEAD + MAX_PAYLOAD_SIZE];
    size_t replySize;
    uint8_t ciuRegisters[256];
    uint8_t rfRegisters[256];
    uint8_t sfrRegisters[256];
    H055ReaderPlace place;
    /* The card the game found with InListPassiveTarget and has not released. */
    bool cardFound;
    uint8_t foundUid[H055_MIFARE_UID_SIZE];
    bool sector0Open;
} H055Reader;

static H055CardSource cardSource;

void h055_set_card_source(H055CardSource source)
{
    cardSource = source;
}

static uint8_t sum_bytes(const uint8_t *bytes, size_t count)
{
    uint8_t sum = 0;
    for (size_t i = 0; i < count; ++i)
        sum += bytes[i];
    return sum;
}

static uint8_t *register_page(H055Reader *reader, uint8_t page)
{
    switch (page) {
    case 0x63:
        return reader->ciuRegisters;
    case 0xa0:
        return reader->rfRegisters;
    case 0xff:
        return reader->sfrRegisters;
    default:
        return NULL;
    }
}

static void reset_registers(H055Reader *reader)
{
    memset(reader->ciuRegisters, 0, sizeof(reader->ciuRegisters));
    memset(reader->rfRegisters, 0, sizeof(reader->rfRegisters));
    memset(reader->sfrRegisters, 0, sizeof(reader->sfrRegisters));
}

static void forget_card(H055Reader *reader)
{
    reader->cardFound = false;
    reader->sector0Open = false;
}

static bool card_on_reader(const H055Reader *reader, H055MifareCard *card)
{
    return cardSource && cardSource(reader->place, card);
}

/* The card the game found, if it is still on the reader. */
static bool found_card(H055Reader *reader, H055MifareCard *card)
{
    if (reader->cardFound && card_on_reader(reader, card) &&
        memcmp(card->uid, reader->foundUid, sizeof(card->uid)) == 0)
        return true;
    forget_card(reader);
    return false;
}

/* InListPassiveTarget for one Type A card. After the two fixed bytes the game
 * may name the UID of the card it wants. FeliCa cards are not emulated. */
static int list_card(H055Reader *reader, const uint8_t *data, size_t size, uint8_t *reply)
{
    H055MifareCard card;
    const uint8_t *wantedUid = data + 2;
    const size_t wantedSize = size - 2;
    forget_card(reader);
    reply[0] = 0; /* No cards detected. */
    if (data[1] != TYPE_A_106_KBPS || !card_on_reader(reader, &card))
        return 1;
    if (wantedSize && (wantedSize != sizeof(card.uid) || memcmp(wantedUid, card.uid, wantedSize) != 0))
        return 1;

    reader->cardFound = true;
    memcpy(reader->foundUid, card.uid, sizeof(card.uid));
    reply[0] = 1;
    reply[1] = CARD_TARGET;
    reply[2] = card.sensRes[0];
    reply[3] = card.sensRes[1];
    reply[4] = card.selRes;
    reply[5] = sizeof(card.uid);
    memcpy(reply + 6, card.uid, sizeof(card.uid));
    return 6 + (int)sizeof(card.uid);
}

/* InDataExchange with a Mifare Classic command. Only what a game needs to
 * read sector 0 with key A is emulated; writing, value commands and key B
 * are not. */
static int exchange_with_card(H055Reader *reader, const uint8_t *data, size_t size, uint8_t *reply)
{
    H055MifareCard card;
    if (size < 3 || data[0] != CARD_TARGET)
        return -1;
    const uint8_t command = data[1];
    const uint8_t block = data[2];
    const uint8_t *arguments = data + 3;
    const size_t argumentsSize = size - 3;
    if (command != MIFARE_AUTHENTICATE_A && command != MIFARE_AUTHENTICATE_B && command != MIFARE_READ)
        return -1;

    if (!found_card(reader, &card)) {
        reply[0] = RF_TIMEOUT;
        return 1;
    }

    if (command == MIFARE_READ) {
        if (argumentsSize)
            return -1;
        /* A card does not answer a read it has not opened the sector for. */
        if (!reader->sector0Open || block >= H055_MIFARE_SECTOR_BLOCKS) {
            reader->sector0Open = false;
            reply[0] = RF_TIMEOUT;
            return 1;
        }
        reply[0] = STATUS_OK;
        memcpy(reply + 1, card.sector0[block], H055_MIFARE_BLOCK_SIZE);
        if (block == MIFARE_TRAILER_BLOCK)
            memset(reply + 1, 0, H055_MIFARE_KEY_SIZE); /* key A reads as zeros */
        return 1 + H055_MIFARE_BLOCK_SIZE;
    }

    if (argumentsSize != H055_MIFARE_KEY_SIZE + sizeof(card.uid))
        return -1;
    const uint8_t *key = arguments;
    const uint8_t *uid = arguments + H055_MIFARE_KEY_SIZE;
    reader->sector0Open = command == MIFARE_AUTHENTICATE_A && block < H055_MIFARE_SECTOR_BLOCKS &&
                          memcmp(key, card.sector0[MIFARE_TRAILER_BLOCK], H055_MIFARE_KEY_SIZE) == 0 &&
                          memcmp(uid, card.uid, sizeof(card.uid)) == 0;
    if (!reader->sector0Open) {
        if (block >= H055_MIFARE_SECTOR_BLOCKS)
            log_debug(plfJvs, "H055: only sector 0 of a card is emulated (block %u refused)", block);
        else if (command == MIFARE_AUTHENTICATE_B)
            log_debug(plfJvs, "H055: key B of a card is not emulated");
    }
    reply[0] = reader->sector0Open ? STATUS_OK : MIFARE_AUTHENTICATION_ERROR;
    return 1;
}

static int read_registers(H055Reader *reader, const uint8_t *data, size_t size, uint8_t *reply)
{
    if (!size || size % 2)
        return -1;

    for (size_t i = 0; i < size; i += 2) {
        const uint8_t *page = register_page(reader, data[i]);
        if (!page)
            return -1;
        reply[i / 2] = page[data[i + 1]];
    }
    return (int)(size / 2);
}

static int write_registers(H055Reader *reader, const uint8_t *data, size_t size, uint8_t *reply)
{
    if (!size || size % 3)
        return -1;

    /* Validate every address before changing any register. */
    for (size_t i = 0; i < size; i += 3) {
        if (!register_page(reader, data[i]))
            return -1;
    }
    for (size_t i = 0; i < size; i += 3)
        register_page(reader, data[i])[data[i + 1]] = data[i + 2];
    reply[0] = 0;
    return 1;
}

/* BngRw sends RC-S956 commands. Return the number of reply data bytes,
 * or -1 when the command or its arguments are unsupported. */
static int command_reply(H055Reader *reader, uint8_t command, const uint8_t *data,
                         size_t size, uint8_t *reply)
{
    switch (command) {
    case GET_FIRMWARE_VERSION: {
        static const uint8_t version[] = {0x32, 0x01, 0x06, 0x07};
        if (size)
            break;
        memcpy(reply, version, sizeof(version));
        return sizeof(version);
    }
    case READ_REGISTER:
        return read_registers(reader, data, size, reply);
    case WRITE_REGISTER:
        return write_registers(reader, data, size, reply);
    case GET_READER_VERSION: {
        static const uint8_t version[] = {0, 0, 0x10};
        if (size)
            break;
        memcpy(reply, version, sizeof(version));
        return sizeof(version);
    }
    case CONTROL_READER:
        if (size != 2)
            break;
        switch (data[0]) {
        case 0x00: /* Reset */
            reset_registers(reader);
            forget_card(reader);
            return 0;
        case 0x01: /* LED */
        case 0x08: /* Buzzer */
            return 0;
        default:
            return -1;
        }
    case RESET:
        if (size != 1)
            break;
        reset_registers(reader);
        forget_card(reader); /* the RF field goes off, so the card starts over */
        return 0;
    case SET_SERIAL_BAUD_RATE:
        return size == 1 ? 0 : -1;
    case SET_PARAMETERS:
        return size == 1 ? 0 : -1;
    case RF_CONFIGURATION:
        return size ? 0 : -1;
    case IN_LIST_PASSIVE_TARGET:
        if (size < 2)
            break;
        return list_card(reader, data, size, reply);
    case IN_DATA_EXCHANGE:
        return exchange_with_card(reader, data, size, reply);
    case IN_SELECT: {
        H055MifareCard card;
        if (size != 1 || data[0] != CARD_TARGET)
            break;
        reply[0] = found_card(reader, &card) ? STATUS_OK : RF_TIMEOUT;
        return 1;
    }
    case IN_DESELECT:
    case IN_RELEASE: {
        /* The RC-S956 repeats the card number before the status (WMN4r
         * expects 4 bytes: D5, the command + 1, 01 and the status). */
        H055MifareCard card;
        if (size != 2 || data[0] != CARD_TARGET)
            break;
        reply[0] = CARD_TARGET;
        reply[1] = STATUS_OK;
        if (command == IN_DESELECT && !found_card(reader, &card))
            reply[1] = RF_TIMEOUT;
        reader->sector0Open = false;
        if (command == IN_RELEASE)
            forget_card(reader);
        return 2;
    }
    case IN_COMMUNICATE_THRU:
    case IN_COMMUNICATE_THRU_TIMEOUT:
        if (!size)
            break;
        reply[0] = RF_TIMEOUT;
        return 1;
    }
    return -1;
}

static void queue_reply(H055Reader *reader, const uint8_t *request, size_t size)
{
    if (reader->replySize || size < 2 || request[0] != HOST_TO_READER)
        return;

    uint8_t *frame = reader->reply + sizeof(ack);
    uint8_t *payload = frame + FRAME_HEADER_SIZE;
    const int replySize = command_reply(reader, request[1], request + 2, size - 2, payload + 2);
    size_t length;
    if (replySize < 0) {
        log_debug(plfJvs, "H055: unsupported command %02x (%zu bytes)", request[1], size);
        payload[0] = ERROR_FRAME;
        length = 1;
    } else {
        payload[0] = READER_TO_HOST;
        payload[1] = request[1] + 1;
        length = 2 + (size_t)replySize;
    }

    memcpy(reader->reply, ack, sizeof(ack));
    frame[0] = 0;
    frame[1] = 0;
    frame[2] = 0xff;
    frame[3] = (uint8_t)length;
    frame[4] = (uint8_t)-length;
    frame[FRAME_HEADER_SIZE + length] = (uint8_t)-sum_bytes(payload, length);
    frame[FRAME_HEADER_SIZE + length + 1] = 0;
    reader->replySize = sizeof(ack) + FRAME_OVERHEAD + length;
}

static void consume_frames(H055Reader *reader)
{
    uint8_t *frame = reader->request;
    size_t offset = 0;
    while (reader->requestSize - offset >= FRAME_HEADER_SIZE) {
        uint8_t *packet = frame + offset;
        size_t available = reader->requestSize - offset;
        if (packet[0] || packet[1] || packet[2] != 0xff) {
            ++offset;
            continue;
        }

        const size_t length = packet[3];
        if (!length && packet[4] == 0xff) {
            if (available < sizeof(ack))
                break;
            if (packet[5] == 0)
                reader->replySize = 0;
            offset += sizeof(ack);
            continue;
        }
        if (!length || length > MAX_PAYLOAD_SIZE || (uint8_t)(length + packet[4]) != 0) {
            ++offset;
            continue;
        }
        const size_t frameSize = FRAME_OVERHEAD + length;
        if (available < frameSize)
            break;
        if (packet[frameSize - 1] == 0 && sum_bytes(packet + FRAME_HEADER_SIZE, length + 1) == 0)
            queue_reply(reader, packet + FRAME_HEADER_SIZE, length);
        offset += frameSize;
    }
    reader->requestSize -= offset;
    if (offset)
        memmove(frame, frame + offset, reader->requestSize);
}

static ssize_t reader_write(int fd, const void *buffer, size_t count)
{
    H055Reader *reader = getDevice(fd)->privateData;
    const uint8_t *bytes = buffer;
    for (size_t i = 0; i < count; ++i) {
        reader->request[reader->requestSize++] = bytes[i];
        consume_frames(reader);
    }
    return count;
}

static ssize_t reader_read(int fd, void *buffer, size_t count)
{
    H055Reader *reader = getDevice(fd)->privateData;
    if (!count)
        return 0;
    if (!reader->replySize) {
        errno = EAGAIN;
        return -1;
    }
    if (count > reader->replySize)
        count = reader->replySize;
    memcpy(buffer, reader->reply, count);
    reader->replySize -= count;
    memmove(reader->reply, reader->reply + count, reader->replySize);
    return count;
}

static bool reader_read_ready(int fd)
{
    const H055Reader *reader = getDevice(fd)->privateData;
    return reader->replySize != 0;
}

static int reader_close(int fd)
{
    H055Reader *reader = getDevice(fd)->privateData;
    reader->requestSize = 0;
    reader->replySize = 0;
    reset_registers(reader);
    forget_card(reader);
    return 0;
}

void h055_attach(bool includeDispenserReader)
{
    static struct {
        char *path;
        DeviceTypeNew type;
        H055Reader state;
    } readers[] = {
        [H055_MAIN_READER] = {.path = "/dev/ttyS3", .type = DEVICE_TYPE_SERIAL3},
        [H055_DISPENSER_READER] = {.path = "/dev/ttyS1", .type = DEVICE_TYPE_SERIAL1},
    };
    const size_t count = includeDispenserReader ? sizeof(readers) / sizeof(readers[0]) : 1;
    for (size_t i = 0; i < count; ++i) {
        readers[i].state = (H055Reader){.place = (H055ReaderPlace)i};
        DeviceDescriptor device = {
            .fd = -1,
            .mountPoint = readers[i].path,
            .redirectPoint = "NUL",
            .emulate = 1,
            .type = readers[i].type,
            .name = "H055",
            .read = reader_read,
            .write = reader_write,
            .close = reader_close,
            .readReady = reader_read_ready,
            .privateData = &readers[i].state,
        };
        if (attachDevice(&device) != 0)
            log_error(plfJvs, "H055: cannot attach reader on %s", device.mountPoint);
    }
}
