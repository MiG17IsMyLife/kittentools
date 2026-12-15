#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S
#include <windows.h>

#include "wmmt4CardReader.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../h055.h"
#include "../h055Pcsc.h"
#include "log/log.h"
#include "wmmt4Card.h"
#include "wmmt4Config.h"
#include "wmmt4Str400.h"

extern char g_ElfName[];

static const char cardFolder[] = "kitten/cards";

typedef enum {
    READER_EMPTY,
    CARD_SHOWN,
    CARD_REFUSED,
} FileCardState;

static Wmmt4CardTables tables;
static bool tablesFound;
static atomic_bool cardHeld;
/* Only the thread that talks to the main reader uses these. */
static FileCardState fileCardState;
static H055Card fileCard;
static bool usePcsc;
static bool useSerial;
/* The dispenser runs on the JVS thread and its reader on another. */
static CRITICAL_SECTION dispenserLock;
static H055Card takenCard;
static bool dispenserReaderHasCard;
static H055Card dispenserReaderCard;

bool wmmt4_card_reader_external(void)
{
    return useSerial;
}

void wmmt4_card_reader_hold(bool held)
{
    atomic_store(&cardHeld, held);
}

/* The keys and the access code table are read from the game binary, not kept in the source. */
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

static const char *reader_card(const Wmmt4Card *card, H055Card *readerCard)
{
    Wmmt4CardSector sector;
    const char *refusal = wmmt4_card_sector(&tables, card, &sector);
    if (refusal)
        return refusal;
    /* ATQA 0004: read from a real Banapassport card (2026-12-08). */
    readerCard->sensRes[0] = 0x00;
    readerCard->sensRes[1] = 0x04;
    readerCard->kind = H055_TYPE_A_CARD;
    readerCard->selRes = card->sak;
    readerCard->uidSize = WMMT4_CARD_UID_SIZE;
    memcpy(readerCard->uid, card->uid, WMMT4_CARD_UID_SIZE);
    readerCard->relayed = false;
    memcpy(readerCard->sector0, sector.blocks, sizeof(readerCard->sector0));
    return NULL;
}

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
    return reader_card(&card, &fileCard);
}

static bool main_reader_card(H055Card *card)
{
    if (!Wmmt4Config.card_file[0])
        return false;
    if (!atomic_load(&cardHeld)) {
        if (fileCardState == CARD_SHOWN)
            log_info(plfJvs, "WMMT4: card taken off the reader");
        fileCardState = READER_EMPTY;
        return false;
    }
    if (fileCardState == READER_EMPTY) {
        const char *refusal = load_main_card();
        if (refusal) {
            log_warn(plfJvs, "WMMT4: card %s is not used: %s", Wmmt4Config.card_file, refusal);
            fileCardState = CARD_REFUSED;
        } else {
            log_info(plfJvs, "WMMT4: card %s put on the reader", Wmmt4Config.card_file);
            fileCardState = CARD_SHOWN;
        }
    }
    if (fileCardState != CARD_SHOWN)
        return false;
    *card = fileCard;
    return true;
}

static bool card_in_folder(const Wmmt4CardFolder *folder, const Wmmt4Card *card, unsigned *number)
{
    for (size_t i = 0; i < folder->count; ++i) {
        const Wmmt4CardFile *file = &folder->files[i];
        if (!file->refusal && memcmp(file->card.uid, card->uid, sizeof(card->uid)) == 0 &&
            strcmp(file->card.accessCode, card->accessCode) == 0) {
            *number = file->number;
            return true;
        }
    }
    return false;
}

static void save_real_card(const H055Card *shown)
{
    if (!Wmmt4Config.pcsc_save_card || shown->uidSize != WMMT4_CARD_UID_SIZE)
        return;
    Wmmt4CardSector read;
    bool readAll = h055_pcsc_authenticate(false, 0, Wmmt4CardKeyA) == H055_CARD_DONE;
    for (int block = 0; readAll && block < WMMT4_CARD_BLOCKS; ++block)
        readAll = h055_pcsc_read((uint8_t)block, read.blocks[block]) == H055_CARD_DONE;
    h055_pcsc_reselect(); /* the game expects a card that has not been opened */
    if (!readAll) {
        log_info(plfJvs, "WMMT4: the card is not saved: sector 0 does not open with the Banapassport key");
        return;
    }

    Wmmt4Card card;
    const char *refusal = wmmt4_card_from_sector(&tables, &read, shown->selRes, &card);
    SecureZeroMemory(&read, sizeof(read));
    Wmmt4CardFolder folder = {0};
    if (!refusal)
        refusal = wmmt4_card_folder_read(&tables, cardFolder, &folder);
    if (refusal) {
        log_warn(plfJvs, "WMMT4: the card is not saved: %s", refusal);
        SecureZeroMemory(&card, sizeof(card));
        return;
    }
    unsigned number;
    char name[WMMT4_CARD_FILE_NAME_SIZE];
    if (card_in_folder(&folder, &card, &number)) {
        wmmt4_card_file_name(number, name);
        log_info(plfJvs, "WMMT4: the card is saved already as %s", name);
    } else {
        char path[512];
        wmmt4_card_file_name(wmmt4_card_folder_next_number(&folder), name);
        snprintf(path, sizeof(path), "%s/%s", cardFolder, name);
        CreateDirectoryA(cardFolder, NULL); /* it may be there already */
        refusal = wmmt4_card_write_file(path, &card);
        if (refusal)
            log_warn(plfJvs, "WMMT4: the card is not saved (%s): %s", path, refusal);
        else
            log_info(plfJvs, "WMMT4: the card is saved as %s", path);
    }
    wmmt4_card_folder_free(&folder);
    SecureZeroMemory(&card, sizeof(card));
}

static bool dispenser_reader_card(H055Card *card)
{
    EnterCriticalSection(&dispenserLock);
    bool hasCard = dispenserReaderHasCard;
    if (hasCard)
        *card = dispenserReaderCard;
    LeaveCriticalSection(&dispenserLock);
    return hasCard;
}

static bool card_on_reader(H055ReaderPlace reader, H055Card *card)
{
    if (reader == H055_MAIN_READER)
        return usePcsc ? h055_pcsc_card(card) : main_reader_card(card);
    return dispenser_reader_card(card);
}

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

/* The stacker never runs out. */
static bool dispenser_has_cards(void)
{
    return tablesFound;
}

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

    usePcsc = _stricmp(Wmmt4Config.card_reader, "pcsc") == 0;
    useSerial = _stricmp(Wmmt4Config.card_reader, "serial") == 0;
    if (!usePcsc && !useSerial && _stricmp(Wmmt4Config.card_reader, "file") != 0)
        log_warn(plfJvs, "WMMT4: unknown card_reader '%s'; using file", Wmmt4Config.card_reader);
    if (useSerial && !Wmmt4Config.card_reader_port[0]) {
        log_warn(plfJvs, "WMMT4: card_reader = serial needs card_reader_port; using file");
        useSerial = false;
    }
    if (useSerial)
        log_info(plfJvs, "WMMT4: the main reader is the reader on %s; card_file is not used",
                 Wmmt4Config.card_reader_port);

    const char *refusal = read_tables();
    if (refusal) {
        log_warn(plfJvs, "WMMT4: cards cannot be used: %s", refusal);
        return;
    }
    tablesFound = true;
    h055_set_card_source(card_on_reader);

    if (useSerial)
        return;
    if (usePcsc) {
        h055_pcsc_attach(Wmmt4Config.pcsc_reader, save_real_card);
        log_info(plfJvs, "WMMT4: the main reader shows the cards put on a PC/SC reader; card_file is not used");
        return;
    }
    if (Wmmt4Config.card_file[0])
        log_info(plfJvs, "WMMT4: card %s/%s is on the reader while its key or button is held", cardFolder,
                 Wmmt4Config.card_file);
    else
        log_info(plfJvs, "WMMT4: no card for the main reader (card_file is empty)");
}
