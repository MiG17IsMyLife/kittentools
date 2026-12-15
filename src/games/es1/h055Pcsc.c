#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "h055Pcsc.h"

#include <string.h>

#include "devices/pcscFelica.h"
#include "devices/pcscMifare.h"
#include "log/log.h"

static const char *readerName;
static H055PcscNewCard newCardHook;
static PcscReader *reader;
static bool readerRefused;
static bool cardKnown;
static PcscCard knownCard;
static bool cardShown;
static H055Card shownCard;

static bool open_reader(void)
{
    if (reader)
        return true;
    if (readerRefused)
        return false;
    const char *refusal = pcsc_reader_open(readerName, &reader);
    if (refusal) {
        log_error(plfJvs, "H055: the PC/SC reader cannot be used: %s", refusal);
        readerRefused = true;
        return false;
    }
    log_info(plfJvs, "H055: cards are read on PC/SC reader %s", pcsc_reader_name(reader));
    return true;
}

static bool type_a_card(const PcscCard *real, H055Card *card)
{
    memset(card, 0, sizeof(*card));
    if (!pcsc_type_a_answers(real, card->sensRes, &card->selRes))
        return false;
    card->kind = H055_TYPE_A_CARD;
    card->uidSize = real->idSize;
    memcpy(card->uid, real->id, real->idSize);
    card->relayed = true;
    return true;
}

static bool felica_card(const PcscCard *real, H055Card *card)
{
    if (real->idSize != H055_FELICA_IDM_SIZE)
        return false;
    memset(card, 0, sizeof(*card));
    card->kind = H055_FELICA_CARD;
    card->uidSize = real->idSize;
    memcpy(card->uid, real->id, real->idSize);
    card->relayed = true;
    return true;
}

static bool same_card(const PcscCard *a, const PcscCard *b)
{
    return a->idSize == b->idSize && memcmp(a->id, b->id, a->idSize) == 0;
}

static void show_new_card(const PcscCard *real)
{
    cardShown = false;
    if (real->standard == PCSC_CARD_FELICA) {
        if (felica_card(real, &shownCard)) {
            log_info(plfJvs, "H055: FeliCa card put on the PC/SC reader");
            cardShown = true;
        } else {
            log_info(plfJvs, "H055: the FeliCa card on the PC/SC reader is not shown to the game (its IDm is %u bytes)",
                     real->idSize);
        }
        return;
    }
    if (real->standard != PCSC_CARD_ISO14443A) {
        log_info(plfJvs, "H055: the card on the PC/SC reader is not shown to the game (neither Type A nor FeliCa)");
        return;
    }
    if (!type_a_card(real, &shownCard)) {
        log_info(plfJvs, "H055: the card on the PC/SC reader is not shown to the game "
                         "(card name %04X with a %u-byte UID: its SAK is not known)",
                 real->cardName, real->idSize);
        return;
    }
    log_info(plfJvs, "H055: card put on the PC/SC reader (card name %04X, %u-byte UID)", real->cardName,
             real->idSize);
    cardShown = true;
    if (newCardHook)
        newCardHook(&shownCard);
}

bool h055_pcsc_card(H055Card *card)
{
    if (!open_reader())
        return false;
    PcscCard real;
    if (!pcsc_reader_card(reader, &real)) {
        if (cardKnown)
            log_info(plfJvs, "H055: card taken off the PC/SC reader");
        cardKnown = false;
        cardShown = false;
        return false;
    }
    if (!cardKnown || !same_card(&real, &knownCard)) {
        knownCard = real;
        cardKnown = true;
        show_new_card(&real);
    }
    SecureZeroMemory(&real, sizeof(real));
    if (!cardShown)
        return false;
    *card = shownCard;
    return true;
}

static H055CardAnswer answer_of(PcscResult result)
{
    switch (result) {
    case PCSC_DONE:
        return H055_CARD_DONE;
    case PCSC_REFUSED:
        return H055_CARD_REFUSED;
    case PCSC_NO_CARD:
        break;
    }
    return H055_CARD_GONE;
}

H055CardAnswer h055_pcsc_authenticate(bool keyB, uint8_t block, const uint8_t key[H055_MIFARE_KEY_SIZE])
{
    if (!reader)
        return H055_CARD_GONE;
    PcscResult result = pcsc_mifare_authenticate(reader, keyB, block, key);
    if (result == PCSC_REFUSED)
        pcsc_reader_reselect(reader);
    return answer_of(result);
}

H055CardAnswer h055_pcsc_read(uint8_t block, uint8_t data[H055_MIFARE_BLOCK_SIZE])
{
    if (!reader)
        return H055_CARD_GONE;
    return answer_of(pcsc_mifare_read(reader, block, data));
}

void h055_pcsc_reselect(void)
{
    if (reader)
        pcsc_reader_reselect(reader);
}

static H055CardAnswer relay_authenticate(H055ReaderPlace place, bool keyB, uint8_t block,
                                         const uint8_t key[H055_MIFARE_KEY_SIZE])
{
    if (place != H055_MAIN_READER)
        return H055_CARD_GONE;
    return h055_pcsc_authenticate(keyB, block, key);
}

static H055CardAnswer relay_read(H055ReaderPlace place, uint8_t block, uint8_t data[H055_MIFARE_BLOCK_SIZE])
{
    if (place != H055_MAIN_READER)
        return H055_CARD_GONE;
    return h055_pcsc_read(block, data);
}

static H055CardAnswer relay_felica(H055ReaderPlace place, const uint8_t *command, uint8_t commandSize,
                                   uint8_t response[H055_FELICA_FRAME_MAX], uint8_t *responseSize)
{
    if (place != H055_MAIN_READER || !reader)
        return H055_CARD_GONE;
    size_t size = 0;
    PcscResult result = pcsc_felica_exchange(reader, command, commandSize, response, &size);
    *responseSize = (uint8_t)size;
    return answer_of(result);
}

void h055_pcsc_attach(const char *name, H055PcscNewCard newCard)
{
    static const H055CardRelay relay = {
        .authenticate = relay_authenticate,
        .read = relay_read,
        .felica = relay_felica,
    };
    readerName = name;
    newCardHook = newCard;
    h055_set_card_relay(&relay);
}
