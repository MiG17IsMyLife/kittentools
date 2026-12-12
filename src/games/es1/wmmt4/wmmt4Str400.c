#include "wmmt4Str400.h"

#include <string.h>
#include "log/log.h"

enum {
    STX = 0x02,
    ETX = 0x03,
    HEADER_SIZE = 4,
    FRAME_OVERHEAD = HEADER_SIZE + 2,
    COMMAND_RESET = '0',
    COMMAND_STATUS = '2',
    COMMAND_EJECT = '4',
    COMMAND_CARRY = 'A',
    /* The data byte of an eject command. */
    EJECT_FROM_STACKER_TERMINAL = '0',
    EJECT_FROM_STACKER_DRIVE = '1',
    EJECT_FROM_READER = '2',
    ACCEPTED = '1',
    REFUSED = '0',
    /* The sensor byte of a status reply. The game tests only the stacker bit. */
    SENSOR_REST = 0x20,
    SENSOR_CARD_IN_STACKER = 0x08,
    /* The control byte of a status reply. */
    CONTROL_HOME = '1',
    CONTROL_MOVING = '2',
    CONTROL_AT_READER = '3',
    /* How long the mechanism reports "moving". Guesses, not the real
     * machine's times: the game only waits for the end, up to 30 seconds. */
    CARRY_MILLISECONDS = 3000,
    EJECT_MILLISECONDS = 2000,
};

typedef enum {
    CARD_HOME, /* no card on the way; the next one waits in the stacker */
    CARD_CARRIED,
    CARD_AT_READER,
    CARD_EJECTED,
} CardPlace;

/* The JVS transport serializes calls to the card dispenser. */
static uint8_t request[128];
static size_t requestSize;
static uint8_t reply[64];
static size_t replySize;
static bool reported;
static const Wmmt4Str400Machine *machine;
static CardPlace place;
static uint64_t moveStart;

void wmmt4_str400_attach(const Wmmt4Str400Machine *attached)
{
    machine = attached;
}

/* A reset of the serial line. The mechanism and a card in it stay where they are. */
void wmmt4_str400_reset(void)
{
    requestSize = 0;
    replySize = 0;
}

static uint8_t checksum(const uint8_t *frame, size_t size)
{
    uint8_t value = 0;
    for (size_t i = 1; i < size - 2; ++i)
        value += frame[i];
    return value;
}

/* Let a movement that has taken its time come to its end. */
static void settle(void)
{
    if (!machine || (place != CARD_CARRIED && place != CARD_EJECTED))
        return;
    const uint64_t elapsed = machine->milliseconds() - moveStart;
    if (place == CARD_CARRIED && elapsed >= CARRY_MILLISECONDS) {
        place = CARD_AT_READER;
        machine->card_at_reader();
    } else if (place == CARD_EJECTED && elapsed >= EJECT_MILLISECONDS) {
        place = CARD_HOME;
    }
}

static bool has_cards(void)
{
    return machine && machine->has_cards();
}

static void start_move(CardPlace movement)
{
    place = movement;
    moveStart = machine->milliseconds();
}

static uint8_t carry(void)
{
    if (place != CARD_HOME || !has_cards() || !machine->take_card())
        return REFUSED;
    start_move(CARD_CARRIED);
    return ACCEPTED;
}

static uint8_t eject(uint8_t from)
{
    if (from == EJECT_FROM_READER) {
        if (place != CARD_AT_READER)
            return REFUSED;
        machine->card_left_reader();
        start_move(CARD_EJECTED);
        return ACCEPTED;
    }
    if (from != EJECT_FROM_STACKER_TERMINAL && from != EJECT_FROM_STACKER_DRIVE)
        return REFUSED;
    /* Straight from the stacker: the card goes out without being read. */
    if (place != CARD_HOME || !has_cards() || !machine->take_card())
        return REFUSED;
    start_move(CARD_EJECTED);
    return ACCEPTED;
}

static uint8_t control_state(void)
{
    switch (place) {
    case CARD_CARRIED:
    case CARD_EJECTED:
        return CONTROL_MOVING;
    case CARD_AT_READER:
        return CONTROL_AT_READER;
    case CARD_HOME:
        break;
    }
    return CONTROL_HOME;
}

static void reply_to(uint8_t command, const uint8_t *data, size_t dataSize)
{
    uint8_t response[] = {STX, command, 0, 1, ACCEPTED, 0, 0, 0, 0, ETX};
    size_t size = FRAME_OVERHEAD + 1;
    settle();
    switch (command) {
    case COMMAND_RESET:
        if (dataSize != 0)
            return;
        break;
    case COMMAND_STATUS:
        if (dataSize != 0)
            return;
        response[3] = 4;
        response[5] = SENSOR_REST | (has_cards() ? SENSOR_CARD_IN_STACKER : 0);
        response[6] = control_state();
        size = FRAME_OVERHEAD + 4;
        break;
    case COMMAND_CARRY:
        if (dataSize != 0)
            return;
        response[4] = carry();
        break;
    case COMMAND_EJECT:
        if (dataSize != 1)
            return;
        response[4] = eject(data[0]);
        break;
    default:
        return;
    }

    if (size > sizeof(reply) - replySize)
        return;
    response[size - 2] = checksum(response, size);
    response[size - 1] = ETX;
    memcpy(reply + replySize, response, size);
    replySize += size;
    if (!reported) {
        log_info(plfJvs, "WMMT4: STR400 dispenser responded to command %c", command);
        reported = true;
    }
}

void wmmt4_str400_write(const uint8_t *bytes, size_t count)
{
    if (count > sizeof(request) - requestSize)
        requestSize = 0;
    if (count > sizeof(request))
        return;
    memcpy(request + requestSize, bytes, count);
    requestSize += count;

    size_t offset = 0;
    while (offset < requestSize) {
        const uint8_t *frame = request + offset;
        size_t remaining = requestSize - offset;
        if (frame[0] != STX) {
            ++offset;
            continue;
        }
        if (remaining < HEADER_SIZE)
            break;
        size_t size = FRAME_OVERHEAD + ((size_t)frame[2] << 8) + frame[3];
        if (size > sizeof(request)) {
            ++offset;
            continue;
        }
        if (size > remaining)
            break;
        if (frame[size - 1] == ETX && frame[size - 2] == checksum(frame, size))
            reply_to(frame[1], frame + HEADER_SIZE, size - FRAME_OVERHEAD);
        offset += size;
    }
    requestSize -= offset;
    memmove(request, request + offset, requestSize);
}

size_t wmmt4_str400_read(uint8_t *bytes, size_t count)
{
    if (count > replySize)
        count = replySize;
    memcpy(bytes, reply, count);
    replySize -= count;
    memmove(reply, reply + count, replySize);
    return count;
}
