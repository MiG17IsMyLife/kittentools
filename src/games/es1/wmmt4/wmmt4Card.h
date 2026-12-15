#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Banapassport cards (Mifare Classic 1K) as WMMT4 reads them: the access
 * code, sector 0 and the card files in kitten/cards. Nothing here touches the
 * reader or the dispenser. */

enum {
    WMMT4_CARD_VERSIONS = 8,
    WMMT4_CARD_ISSUED_VERSION = 0,
    WMMT4_CARD_KEY_SIZE = 56,
    WMMT4_CARD_ORDER_SIZE = 56,
    WMMT4_CARD_UID_SIZE = 4,
    WMMT4_CARD_BLOCK_SIZE = 16,
    WMMT4_CARD_BLOCKS = 4,
    WMMT4_CARD_SECTOR_KEY_SIZE = 6,
    WMMT4_CARD_ACCESS_CODE_SIZE = 20,
    WMMT4_CARD_MANUFACTURER_DATA_SIZE = 8,
    WMMT4_CARD_FILE_NAME_SIZE = 32,
};

/* SAK values seen on real Banapassport cards (2026-12-15). */
enum {
    WMMT4_CARD_SAK_MIFARE_1K = 0x08,
    WMMT4_CARD_SAK_88 = 0x88,
};

/* One entry of the game's access code table. */
typedef struct {
    uint32_t product;
    char prefix[4];
    uint8_t order[WMMT4_CARD_ORDER_SIZE];
    uint64_t addend;
} Wmmt4AccessCodeRule;

/* The Blowfish keys and the access code table, read from the game binary.
 * kittentools does not carry them in its source. */
typedef struct {
    uint8_t keys[WMMT4_CARD_VERSIONS][WMMT4_CARD_KEY_SIZE];
    Wmmt4AccessCodeRule rules[WMMT4_CARD_VERSIONS];
} Wmmt4CardTables;

/* What a card file holds. */
typedef struct {
    uint8_t uid[WMMT4_CARD_UID_SIZE];
    char accessCode[WMMT4_CARD_ACCESS_CODE_SIZE + 1];
    bool hasManufacturerData;
    uint8_t manufacturerData[WMMT4_CARD_MANUFACTURER_DATA_SIZE]; /* block 0, bytes 8-15 */
    uint8_t sak;
} Wmmt4Card;

/* Sector 0, the only sector the game reads. Block 3 holds key A as the card
 * stores it; a reader never gives it out. */
typedef struct {
    uint8_t blocks[WMMT4_CARD_BLOCKS][WMMT4_CARD_BLOCK_SIZE];
} Wmmt4CardSector;

typedef struct {
    unsigned number;
    Wmmt4Card card;
    const char *refusal; /* NULL when the card can be used */
} Wmmt4CardFile;

typedef struct {
    Wmmt4CardFile *files;
    size_t count;
} Wmmt4CardFolder;

typedef uint32_t (*Wmmt4CardRandom)(void);

extern const uint8_t Wmmt4CardKeyA[WMMT4_CARD_SECTOR_KEY_SIZE];

/* The functions that can refuse return NULL on success, or the reason. */

/* Find the tables by their contents, wherever they are in the binary. */
const char *wmmt4_card_find_tables(const uint8_t *binary, size_t size, Wmmt4CardTables *tables);

/* The game's BNACCardEncodeAccessCode, and the way back. */
bool wmmt4_card_access_code(const Wmmt4CardTables *tables, unsigned version, uint32_t cardId,
                            char accessCode[WMMT4_CARD_ACCESS_CODE_SIZE + 1]);
const char *wmmt4_card_id(const Wmmt4CardTables *tables, const char *accessCode,
                          unsigned *version, uint32_t *cardId);

const char *wmmt4_card_refusal(const Wmmt4CardTables *tables, const Wmmt4Card *card);
const char *wmmt4_card_sector(const Wmmt4CardTables *tables, const Wmmt4Card *card, Wmmt4CardSector *sector);
/* The card file of a real card, from the sector 0 a reader gave (key A read as
 * zeros). Refused unless the file gives the same sector 0 back. */
const char *wmmt4_card_from_sector(const Wmmt4CardTables *tables, const Wmmt4CardSector *read, uint8_t sak,
                                   Wmmt4Card *card);

/* A card for the dispenser: version 0, a UID and an access code that no card
 * in others has, SAK 08, and manufacturer data that stays with the card. */
void wmmt4_card_issue(const Wmmt4CardTables *tables, Wmmt4CardRandom random,
                      const Wmmt4CardFolder *others, Wmmt4Card *card);

/* The lines of a card file: uid and access_code, then manufacturer_data and
 * sak when the card has them (sak 08 when the line is missing). */
const char *wmmt4_card_parse(const char *text, Wmmt4Card *card);
void wmmt4_card_format(const Wmmt4Card *card, char *text, size_t size);

/* banapassportNN.ini: two digits up to 99, then as many as the number needs. */
bool wmmt4_card_file_number(const char *name, unsigned *number);
void wmmt4_card_file_name(unsigned number, char name[WMMT4_CARD_FILE_NAME_SIZE]);

const char *wmmt4_card_read_file(const Wmmt4CardTables *tables, const char *path, Wmmt4Card *card);
/* Does not replace a file that is already there. */
const char *wmmt4_card_write_file(const char *path, const Wmmt4Card *card);

/* Every card file of a folder. A folder that does not exist has no cards. */
const char *wmmt4_card_folder_read(const Wmmt4CardTables *tables, const char *path, Wmmt4CardFolder *folder);
void wmmt4_card_folder_free(Wmmt4CardFolder *folder);
/* The number after the highest one in use. */
unsigned wmmt4_card_folder_next_number(const Wmmt4CardFolder *folder);
