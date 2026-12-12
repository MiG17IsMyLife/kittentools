#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S /* rand_s */
#include <windows.h>

#include "wmmt4CardReader.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../h055.h"
#include "log/log.h"
#include "wmmt4Card.h"
#include "wmmt4Config.h"
#include "wmmt4Str400.h"

extern char g_ElfName[]; /* the game binary kittentools loaded (main.c) */

static const char cardFolder[] = "kitten/cards";

typedef enum {
    READER_EMPTY,
    CARD_SHOWN,
    CARD_REFUSED, /* held, but the card file cannot be used */
} MainReaderState;

static Wmmt4CardTables tables;
static bool tablesFound;
static atomic_bool cardHeld;
/* Only the thread that talks to the main reader uses these. */
static MainReaderState mainReader;
static H055MifareCard mainCard;
/* The dispenser runs on the JVS thread and its reader on another. */
static CRITICAL_SECTION dispenserLock;
static H055MifareCard takenCard; /* the card on its way through the dispenser */
static bool dispenserReaderHasCard;
static H055MifareCard dispenserReaderCard;

void wmmt4_card_reader_hold(bool held)
{
    atomic_store(&cardHeld, held);
}

/* The keys and the access code table are not in the kittentools source.
 * They are read from the game binary each time the game starts. */
static const char *read_tables(void)
{
    FILE *file = fopen(g_ElfName, "rb");
    if (!file)
        return "the game binary cannot be opened";
    const char *refusal = "the game binary cannot be read";
    uint8_t *binary = NULL;
    if (fseek(file, 0, SEEK_END) == 0) {
        long size = ftell(file);
        if (size > 0 && fseek(file, 0, SEEK_SET) == 0 && (binary = malloc((size_t)size)) != NULL &&
            fread(binary, 1, (size_t)size, file) == (size_t)size)
            refusal = wmmt4_card_find_tables(binary, (size_t)size, &tables);
    }
    free(binary);
    fclose(file);
    return refusal;
}

static const char *reader_card(const Wmmt4Card *card, H055MifareCard *readerCard)
{
    Wmmt4CardSector sector;
    const char *refusal = wmmt4_card_sector(&tables, card, &sector);
    if (refusal)
        return refusal;
    /* ATQA 0004 and SAK 08: read from a real Banapassport card (2026-12-08). */
    readerCard->sensRes[0] = 0x00;
    readerCard->sensRes[1] = 0x04;
    readerCard->selRes = 0x08;
    memcpy(readerCard->uid, card->uid, sizeof(readerCard->uid));
    memcpy(readerCard->sector0, sector.blocks, sizeof(readerCard->sector0));
    return NULL;
}

/* ---- The main reader ---- */

/* The card file is read each time the card is put on the reader, so a file
 * changed while the game runs is used from the next touch. */
static const char *load_main_card(void)
{
    const char *name = Wmmt4Config.card_file;
    if (strchr(name, '/') || strchr(name, '\\') || strchr(name, ':'))
        return "card_file must be the name of a file in kitten/cards";
    char path[512];
    if ((size_t)snprintf(path, sizeof(path), "%s/%s", cardFolder, name) >= sizeof(path))
        return "card_file is too long";

    Wmmt4Card card;
    const char *refusal = wmmt4_card_read_file(&tables, path, &card);
    if (refusal)
        return refusal;
    return reader_card(&card, &mainCard);
}

static bool main_reader_card(H055MifareCard *card)
{
    if (!Wmmt4Config.card_file[0])
        return false;
    if (!atomic_load(&cardHeld)) {
        if (mainReader == CARD_SHOWN)
            log_info(plfJvs, "WMMT4: card taken off the reader");
        mainReader = READER_EMPTY;
        return false;
    }
    if (mainReader == READER_EMPTY) {
        const char *refusal = load_main_card();
        if (refusal) {
            log_warn(plfJvs, "WMMT4: card %s is not used: %s", Wmmt4Config.card_file, refusal);
            mainReader = CARD_REFUSED;
        } else {
            log_info(plfJvs, "WMMT4: card %s put on the reader", Wmmt4Config.card_file);
            mainReader = CARD_SHOWN;
        }
    }
    if (mainReader != CARD_SHOWN)
        return false;
    *card = mainCard;
    return true;
}

static bool dispenser_reader_card(H055MifareCard *card)
{
    EnterCriticalSection(&dispenserLock);
    bool hasCard = dispenserReaderHasCard;
    if (hasCard)
        *card = dispenserReaderCard;
    LeaveCriticalSection(&dispenserLock);
    return hasCard;
}

static bool card_on_reader(H055ReaderPlace reader, H055MifareCard *card)
{
    if (reader == H055_MAIN_READER)
        return main_reader_card(card);
    return dispenser_reader_card(card);
}

/* ---- The dispenser ---- */

static uint64_t milliseconds(void)
{
    return GetTickCount64();
}

static uint32_t random_number(void)
{
    unsigned int number = 0;
    rand_s(&number);
    return number;
}

/* The stacker never runs out (a shop that keeps it filled). Without the
 * game's tables no card can be made, and the dispenser reports it empty. */
static bool dispenser_has_cards(void)
{
    return tablesFound;
}

/* A card leaves the stacker: make it and write its file under the next
 * number. Its UID and access code differ from every card in the folder. */
static bool take_card(void)
{
    Wmmt4CardFolder folder;
    const char *refusal = wmmt4_card_folder_read(&tables, cardFolder, &folder);
    if (refusal) {
        log_error(plfJvs, "WMMT4: no card issued: %s", refusal);
        return false;
    }
    Wmmt4Card card;
    char name[WMMT4_CARD_FILE_NAME_SIZE];
    char path[512];
    wmmt4_card_issue(&tables, random_number, &folder, &card);
    wmmt4_card_file_name(wmmt4_card_folder_next_number(&folder), name);
    wmmt4_card_folder_free(&folder);
    snprintf(path, sizeof(path), "%s/%s", cardFolder, name);

    CreateDirectoryA(cardFolder, NULL); /* it may be there already */
    refusal = wmmt4_card_write_file(path, &card);
    if (!refusal)
        refusal = reader_card(&card, &takenCard);
    if (refusal) {
        log_error(plfJvs, "WMMT4: no card issued (%s): %s", path, refusal);
        return false;
    }
    log_info(plfJvs, "WMMT4: the dispenser issued card %s", path);
    return true;
}

static void card_at_dispenser_reader(void)
{
    EnterCriticalSection(&dispenserLock);
    dispenserReaderCard = takenCard;
    dispenserReaderHasCard = true;
    LeaveCriticalSection(&dispenserLock);
}

static void card_left_dispenser_reader(void)
{
    EnterCriticalSection(&dispenserLock);
    dispenserReaderHasCard = false;
    LeaveCriticalSection(&dispenserLock);
}

void wmmt4_card_reader_init(void)
{
    static const Wmmt4Str400Machine dispenser = {
        .milliseconds = milliseconds,
        .has_cards = dispenser_has_cards,
        .take_card = take_card,
        .card_at_reader = card_at_dispenser_reader,
        .card_left_reader = card_left_dispenser_reader,
    };
    InitializeCriticalSection(&dispenserLock);
    wmmt4_str400_attach(&dispenser);

    const char *refusal = read_tables();
    if (refusal) {
        log_warn(plfJvs, "WMMT4: cards cannot be used: %s", refusal);
        return;
    }
    tablesFound = true;
    h055_set_card_source(card_on_reader);
    if (Wmmt4Config.card_file[0])
        log_info(plfJvs, "WMMT4: card %s/%s is on the reader while its key or button is held", cardFolder,
                 Wmmt4Config.card_file);
    else
        log_info(plfJvs, "WMMT4: no card for the main reader (card_file is empty)");
}
