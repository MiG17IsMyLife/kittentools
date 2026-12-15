#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winscard.h>

#include "pcscReader.h"

#include <stdlib.h>
#include <string.h>

enum {
    READER_NAME_MAX = 256,
    ATR_MAX = 36,
    /* PC/SC Part 3: the historical bytes of a contactless storage card. */
    ATR_RID_OFFSET = 7,
    ATR_STANDARD_OFFSET = 12,
    ATR_CARD_NAME_OFFSET = 13,
    ATR_STORAGE_CARD_SIZE = 15,
    STANDARD_ISO14443A_PART3 = 0x03,
    STANDARD_FELICA = 0x11,
    SW_OK = 0x9000,
    CARD_NAME_MIFARE_1K = 0x0001,
    CARD_NAME_MIFARE_ULTRALIGHT = 0x0003,
    CARD_NAME_SAK_88 = 0xff88,
    SINGLE_UID_SIZE = 4,
    DOUBLE_UID_SIZE = 7,
    RESELECT_WAIT_MS = 100, /* without it the card was not selected again (CIR315, 2026-12-15) */
};

static const uint8_t pcscRid[] = {0xa0, 0x00, 0x00, 0x03, 0x06};

struct PcscReader {
    SCARDCONTEXT context;
    char name[READER_NAME_MAX];
    SCARDHANDLE handle;
    DWORD protocol;
    bool connected;
    PcscCard card;
};

static const char *first_reader(SCARDCONTEXT context, char name[READER_NAME_MAX])
{
    char *names = NULL;
    DWORD size = SCARD_AUTOALLOCATE;
    if (SCardListReadersA(context, NULL, (LPSTR)&names, &size) != SCARD_S_SUCCESS)
        return "no PC/SC reader is connected";
    bool fits = strlen(names) < READER_NAME_MAX;
    if (fits)
        strcpy(name, names);
    SCardFreeMemory(context, names);
    return fits ? NULL : "the name of the PC/SC reader is too long";
}

const char *pcsc_reader_open(const char *name, PcscReader **reader)
{
    PcscReader *opened = calloc(1, sizeof(*opened));
    if (!opened)
        return "out of memory";
    if (SCardEstablishContext(SCARD_SCOPE_USER, NULL, NULL, &opened->context) != SCARD_S_SUCCESS) {
        free(opened);
        return "the Windows smart card service is not running";
    }
    const char *refusal = NULL;
    if (name && name[0]) {
        if (strlen(name) < READER_NAME_MAX)
            strcpy(opened->name, name);
        else
            refusal = "the name of the PC/SC reader is too long";
    } else {
        refusal = first_reader(opened->context, opened->name);
    }
    if (refusal) {
        SCardReleaseContext(opened->context);
        free(opened);
        return refusal;
    }
    *reader = opened;
    return NULL;
}

static void disconnect(PcscReader *reader, DWORD disposition)
{
    if (!reader->connected)
        return;
    SCardDisconnect(reader->handle, disposition);
    reader->connected = false;
}

void pcsc_reader_close(PcscReader *reader)
{
    if (!reader)
        return;
    disconnect(reader, SCARD_LEAVE_CARD);
    SCardReleaseContext(reader->context);
    free(reader);
}

const char *pcsc_reader_name(const PcscReader *reader)
{
    return reader->name;
}

static PcscResult transmit(PcscReader *reader, const uint8_t *command, DWORD size, uint8_t *data, DWORD capacity,
                           DWORD *dataSize)
{
    uint8_t reply[258];
    DWORD replySize = sizeof(reply);
    SCARD_IO_REQUEST request = {reader->protocol, sizeof(SCARD_IO_REQUEST)};
    if (SCardTransmit(reader->handle, &request, command, size, NULL, reply, &replySize) != SCARD_S_SUCCESS ||
        replySize < 2) {
        disconnect(reader, SCARD_LEAVE_CARD);
        return PCSC_NO_CARD;
    }
    const unsigned status = (unsigned)reply[replySize - 2] << 8 | reply[replySize - 1];
    PcscResult result = status == SW_OK ? PCSC_DONE : PCSC_REFUSED;
    if (data && result == PCSC_DONE) {
        if (replySize - 2 > capacity) {
            result = PCSC_REFUSED;
        } else {
            *dataSize = replySize - 2;
            memcpy(data, reply, replySize - 2);
        }
    }
    SecureZeroMemory(reply, sizeof(reply));
    return result;
}

PcscResult pcsc_reader_transmit(PcscReader *reader, const uint8_t *command, size_t size, uint8_t *data,
                                size_t capacity, size_t *dataSize)
{
    if (!reader->connected)
        return PCSC_NO_CARD;
    DWORD received = 0;
    PcscResult result = transmit(reader, command, (DWORD)size, data, (DWORD)capacity, &received);
    if (dataSize)
        *dataSize = received;
    return result;
}

static void read_atr(PcscReader *reader, PcscCard *card)
{
    uint8_t atr[ATR_MAX];
    DWORD size = sizeof(atr);
    card->standard = PCSC_CARD_OTHER;
    card->cardName = 0;
    if (SCardGetAttrib(reader->handle, SCARD_ATTR_ATR_STRING, atr, &size) != SCARD_S_SUCCESS ||
        size < ATR_STORAGE_CARD_SIZE || memcmp(atr + ATR_RID_OFFSET, pcscRid, sizeof(pcscRid)) != 0)
        return;
    card->cardName = (uint16_t)(atr[ATR_CARD_NAME_OFFSET] << 8 | atr[ATR_CARD_NAME_OFFSET + 1]);
    if (atr[ATR_STANDARD_OFFSET] == STANDARD_ISO14443A_PART3)
        card->standard = PCSC_CARD_ISO14443A;
    else if (atr[ATR_STANDARD_OFFSET] == STANDARD_FELICA)
        card->standard = PCSC_CARD_FELICA;
}

static bool connect_card(PcscReader *reader)
{
    if (SCardConnectA(reader->context, reader->name, SCARD_SHARE_SHARED, SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1,
                      &reader->handle, &reader->protocol) != SCARD_S_SUCCESS)
        return false;
    reader->connected = true;

    static const uint8_t getId[] = {0xff, 0xca, 0x00, 0x00, 0x00};
    uint8_t id[PCSC_CARD_ID_MAX];
    DWORD size = 0;
    PcscCard *card = &reader->card;
    if (transmit(reader, getId, sizeof(getId), id, sizeof(id), &size) != PCSC_DONE || size == 0) {
        disconnect(reader, SCARD_LEAVE_CARD);
        return false;
    }
    card->idSize = (uint8_t)size;
    memcpy(card->id, id, size);
    SecureZeroMemory(id, sizeof(id));
    read_atr(reader, card);
    return true;
}

bool pcsc_reader_card(PcscReader *reader, PcscCard *card)
{
    if (reader->connected) {
        DWORD state = 0;
        DWORD protocol = 0;
        DWORD nameSize = 0;
        if (SCardStatusA(reader->handle, NULL, &nameSize, &state, &protocol, NULL, NULL) != SCARD_S_SUCCESS)
            disconnect(reader, SCARD_LEAVE_CARD);
    }
    if (!reader->connected && !connect_card(reader))
        return false;
    *card = reader->card;
    return true;
}

void pcsc_reader_reselect(PcscReader *reader)
{
    if (!reader->connected)
        return;
    disconnect(reader, SCARD_UNPOWER_CARD);
    Sleep(RESELECT_WAIT_MS);
}

/* ATQA 0044 for a 7-byte UID (ISO/IEC 14443-3); 0004 as on real Banapassport cards (2026-12-08). */
bool pcsc_type_a_answers(const PcscCard *card, uint8_t atqa[2], uint8_t *sak)
{
    switch (card->cardName) {
    case CARD_NAME_MIFARE_1K:
        *sak = 0x08;
        break;
    case CARD_NAME_MIFARE_ULTRALIGHT:
        *sak = 0x00;
        break;
    case CARD_NAME_SAK_88: /* not a standard name; a card whose SAK is 88 (推測, CIR315) */
        *sak = 0x88;
        break;
    default:
        return false;
    }
    if (card->idSize != SINGLE_UID_SIZE && card->idSize != DOUBLE_UID_SIZE)
        return false;
    atqa[0] = 0x00;
    atqa[1] = card->idSize == DOUBLE_UID_SIZE ? 0x44 : 0x04;
    return true;
}
