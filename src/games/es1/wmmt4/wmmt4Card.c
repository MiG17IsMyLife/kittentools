#include "wmmt4Card.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wmmt4Blowfish.h"

enum {
    KEY_ENTRY_SIZE = 0x88,
    KEY_NAME_SIZE = 8,
    RULE_ENTRY_SIZE = 0x48,
    RULE_PREFIX_OFFSET = 4,
    RULE_ORDER_OFFSET = 8,
    RULE_ADDEND_OFFSET = 0x40,
    PREFIX_DIGITS = 3,
    NUMBER_DIGITS = WMMT4_CARD_ACCESS_CODE_SIZE - PREFIX_DIGITS,
    FIELD_BITS = 56,
    CASCADE_TAG = 0x88,   /* first byte of a longer UID's first part */
    RANDOM_ID_TAG = 0x08, /* NXP AN10927: a 4-byte ID starting with 08 is a random one */
    CARD_FILE_LIMIT = 256,
};

static const uint64_t numberLimit = 100000000000000000ULL; /* 10^17 */
static const char fileNameStart[] = "banapassport";
static const char fileNameEnd[] = ".ini";
static const char uidName[] = "uid";
static const char accessCodeName[] = "access_code";
static const char manufacturerDataName[] = "manufacturer_data";
static const char sakName[] = "sak";

/* ucBngKey in the game. A real card opened with it (2026-12-08). */
const uint8_t Wmmt4CardKeyA[WMMT4_CARD_SECTOR_KEY_SIZE] = {0x60, 0x90, 0xd0, 0x06, 0x32, 0xf5};

/* ReadBngMifareHeader accepts only these versions. */
static bool version_is_read(unsigned version)
{
    return version == 0 || version == 3 || version == 6 || version == 7;
}

static uint32_t little_endian(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint8_t xor_of_bytes(const uint8_t *bytes, size_t count)
{
    uint8_t value = 0;
    for (size_t i = 0; i < count; ++i)
        value ^= bytes[i];
    return value;
}

static uint8_t xor_of_number(uint32_t number)
{
    return (uint8_t)(number ^ number >> 8 ^ number >> 16 ^ number >> 24);
}

static uint32_t reversed_bytes(uint32_t number)
{
    return number >> 24 | (number >> 8 & 0xff00) | (number << 8 & 0xff0000) | number << 24;
}

/* ---- The tables in the game binary ---- */

static void key_name(unsigned version, uint8_t name[KEY_NAME_SIZE])
{
    memcpy(name, "NBGIC0\0", KEY_NAME_SIZE);
    name[5] = (uint8_t)('0' + version);
}

static const char *read_rule(const uint8_t *entry, Wmmt4AccessCodeRule *rule)
{
    rule->product = little_endian(entry);
    memcpy(rule->prefix, entry + RULE_PREFIX_OFFSET, sizeof(rule->prefix));
    memcpy(rule->order, entry + RULE_ORDER_OFFSET, sizeof(rule->order));
    rule->addend = 0;
    for (int i = 0; i < 8; ++i)
        rule->addend = rule->addend << 8 | entry[RULE_ADDEND_OFFSET + i];

    if (rule->prefix[PREFIX_DIGITS] != 0)
        return "an access code prefix in the game binary is not 3 characters";
    uint32_t number = 0;
    for (int i = 0; i < PREFIX_DIGITS; ++i) {
        if (!isdigit((unsigned char)rule->prefix[i]))
            return "an access code prefix in the game binary is not a number";
        number = number * 10 + (uint32_t)(rule->prefix[i] - '0');
    }
    if (number != rule->product)
        return "an access code prefix in the game binary differs from its product number";

    bool used[FIELD_BITS] = {false};
    for (int i = 0; i < WMMT4_CARD_ORDER_SIZE; ++i) {
        int place = rule->order[i] % FIELD_BITS;
        if (used[place])
            return "an access code bit order in the game binary uses a place twice";
        used[place] = true;
    }
    return NULL;
}

const char *wmmt4_card_find_tables(const uint8_t *binary, size_t size, Wmmt4CardTables *tables)
{
    const size_t keysSize = (size_t)KEY_ENTRY_SIZE * WMMT4_CARD_VERSIONS;
    const size_t tablesSize = keysSize + (size_t)RULE_ENTRY_SIZE * WMMT4_CARD_VERSIONS;
    uint8_t name[KEY_NAME_SIZE];
    key_name(0, name);

    const uint8_t *keys = NULL;
    for (size_t offset = 0; offset + KEY_NAME_SIZE <= size; ++offset) {
        if (memcmp(binary + offset, name, KEY_NAME_SIZE) != 0)
            continue;
        if (keys)
            return "the game binary has more than one card key table";
        keys = binary + offset;
    }
    if (!keys)
        return "the game binary has no card key table";
    if ((size_t)(binary + size - keys) < tablesSize)
        return "the card key table runs past the end of the game binary";

    for (unsigned version = 0; version < WMMT4_CARD_VERSIONS; ++version) {
        const uint8_t *entry = keys + (size_t)KEY_ENTRY_SIZE * version;
        key_name(version, name);
        if (memcmp(entry, name, KEY_NAME_SIZE) != 0)
            return "the card key table in the game binary is not in the expected order";
        memcpy(tables->keys[version], entry + KEY_NAME_SIZE, WMMT4_CARD_KEY_SIZE);
    }

    /* The access code table follows the last key. */
    const uint8_t *rules = keys + keysSize;
    for (unsigned version = 0; version < WMMT4_CARD_VERSIONS; ++version) {
        const char *refusal = read_rule(rules + (size_t)RULE_ENTRY_SIZE * version, &tables->rules[version]);
        if (refusal)
            return refusal;
    }
    return NULL;
}

/* ---- The access code ---- */

/* The check byte the game calls BCC: every byte of the product number, the
 * application number (always 0) and the card ID. */
static uint8_t code_check(uint32_t product, uint32_t cardId)
{
    return xor_of_number(product) ^ xor_of_number(cardId);
}

/* The 56 bits before they are put in the table's order. Bit 0 is the top one:
 * 2 bits "random", 10 bits product, 4 bits application, 32 bits Namco ID and
 * 8 bits check. */
static uint64_t code_fields(uint32_t product, uint32_t cardId)
{
    uint8_t check = code_check(product, cardId);
    uint64_t random = (uint64_t)(check % 11 & 3); /* "random" by name only */
    uint64_t productField = (product & 3) << 8 | (product >> 2 & 0xff);
    uint64_t namcoId = reversed_bytes(cardId);
    return random << 54 | productField << 44 | namcoId << 8 | check;
}

static uint64_t bit_from_top(uint64_t fields, int place)
{
    return fields >> (FIELD_BITS - 1 - place) & 1;
}

static uint64_t in_table_order(const Wmmt4AccessCodeRule *rule, uint64_t fields)
{
    uint64_t ordered = 0;
    for (int i = 0; i < FIELD_BITS; ++i) {
        int place = rule->order[i] % FIELD_BITS;
        ordered |= bit_from_top(fields, i) << (FIELD_BITS - 1 - place);
    }
    return ordered;
}

static uint64_t out_of_table_order(const Wmmt4AccessCodeRule *rule, uint64_t ordered)
{
    uint64_t fields = 0;
    for (int i = 0; i < FIELD_BITS; ++i) {
        int place = rule->order[i] % FIELD_BITS;
        fields |= bit_from_top(ordered, place) << (FIELD_BITS - 1 - i);
    }
    return fields;
}

bool wmmt4_card_access_code(const Wmmt4CardTables *tables, unsigned version, uint32_t cardId,
                            char accessCode[WMMT4_CARD_ACCESS_CODE_SIZE + 1])
{
    if (version >= WMMT4_CARD_VERSIONS)
        return false;
    const Wmmt4AccessCodeRule *rule = &tables->rules[version];

    /* The game adds byte by byte, so the sum wraps at 64 bits. */
    uint64_t number = in_table_order(rule, code_fields(rule->product, cardId)) + rule->addend;
    if (number >= numberLimit)
        return false;

    memcpy(accessCode, rule->prefix, PREFIX_DIGITS);
    for (int i = WMMT4_CARD_ACCESS_CODE_SIZE - 1; i >= PREFIX_DIGITS; --i) {
        accessCode[i] = (char)('0' + number % 10);
        number /= 10;
    }
    accessCode[WMMT4_CARD_ACCESS_CODE_SIZE] = 0;
    return true;
}

const char *wmmt4_card_id(const Wmmt4CardTables *tables, const char *accessCode,
                          unsigned *version, uint32_t *cardId)
{
    if (strlen(accessCode) != WMMT4_CARD_ACCESS_CODE_SIZE)
        return "the access code is not 20 digits";
    for (int i = 0; i < WMMT4_CARD_ACCESS_CODE_SIZE; ++i) {
        if (!isdigit((unsigned char)accessCode[i]))
            return "the access code is not 20 digits";
    }

    const Wmmt4AccessCodeRule *rule = NULL;
    for (unsigned i = 0; i < WMMT4_CARD_VERSIONS; ++i) {
        if (memcmp(accessCode, tables->rules[i].prefix, PREFIX_DIGITS) == 0) {
            rule = &tables->rules[i];
            *version = i;
        }
    }
    if (!rule)
        return "the access code does not start like a Banapassport card";

    uint64_t number = 0;
    for (int i = PREFIX_DIGITS; i < WMMT4_CARD_ACCESS_CODE_SIZE; ++i)
        number = number * 10 + (uint64_t)(accessCode[i] - '0');
    uint64_t ordered = number - rule->addend;
    if (ordered >> FIELD_BITS)
        return "the access code is not one a card can have";
    *cardId = reversed_bytes((uint32_t)(out_of_table_order(rule, ordered) >> 8));

    /* The other fields follow from the card ID. A code with different ones
     * is not a card's. */
    char again[WMMT4_CARD_ACCESS_CODE_SIZE + 1];
    if (!wmmt4_card_access_code(tables, *version, *cardId, again) || strcmp(again, accessCode) != 0)
        return "the access code is not one a card can have";
    return NULL;
}

/* ---- Sector 0 ---- */

const char *wmmt4_card_refusal(const Wmmt4CardTables *tables, const Wmmt4Card *card)
{
    if (card->uid[0] == CASCADE_TAG)
        return "a 4-byte UID cannot start with 88";
    unsigned version;
    uint32_t cardId;
    const char *refusal = wmmt4_card_id(tables, card->accessCode, &version, &cardId);
    if (refusal)
        return refusal;
    if (!version_is_read(version))
        return "WMMT4 reads only cards whose access code starts with 300, 304, 307 or 308";
    return NULL;
}

/* The last 8 bytes of block 0. On a real card the chip maker writes them and
 * they differ from card to card; the real cards read on 2026-12-08 and
 * 2026-12-15 end with 11. A card file without manufacturer_data gets bytes
 * worked out from its two values, the same each time the card is shown.
 * Apart from the last byte they are not real values (a guess; the game does
 * not use them). */
static void maker_bytes(const Wmmt4Card *card, uint8_t bytes[8])
{
    if (card->hasManufacturerData) {
        memcpy(bytes, card->manufacturerData, WMMT4_CARD_MANUFACTURER_DATA_SIZE);
        return;
    }
    uint64_t mixed = 0xcbf29ce484222325ULL; /* FNV-1a */
    for (int i = 0; i < WMMT4_CARD_UID_SIZE; ++i)
        mixed = (mixed ^ card->uid[i]) * 0x100000001b3ULL;
    for (int i = 0; i < WMMT4_CARD_ACCESS_CODE_SIZE; ++i)
        mixed = (mixed ^ (uint8_t)card->accessCode[i]) * 0x100000001b3ULL;
    for (int i = 0; i < 7; ++i)
        bytes[i] = (uint8_t)(mixed >> (8 * i));
    bytes[7] = 0x11;
}

/* Block 2 and the access conditions differ between the two real cards read
 * on 2026-12-08: a version 0 card has a value block, a version 6 card has
 * its access code. No version 3 or 7 card was read; they are built like the
 * nearest one (a guess; the game reads blocks 0 and 1 only). */
static bool has_value_block(unsigned version)
{
    return version < 6;
}

static void fill_block2(const Wmmt4Card *card, unsigned version, uint8_t *block)
{
    static const uint8_t valueBlock[WMMT4_CARD_BLOCK_SIZE] = {
        0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff, 0x7f, 0x06, 0xf9, 0x06, 0xf9,
    };
    if (has_value_block(version)) {
        memcpy(block, valueBlock, sizeof(valueBlock));
        return;
    }
    /* Six zero bytes, then the 20 digits, two to a byte. */
    memset(block, 0, WMMT4_CARD_BLOCK_SIZE);
    for (int i = 0; i < WMMT4_CARD_ACCESS_CODE_SIZE; i += 2)
        block[6 + i / 2] = (uint8_t)((card->accessCode[i] - '0') << 4 | (card->accessCode[i + 1] - '0'));
}

static void fill_block3(unsigned version, uint8_t *block)
{
    static const uint8_t valueBlockConditions[] = {0x03, 0xcf, 0x0f};
    static const uint8_t accessCodeConditions[] = {0x07, 0x8f, 0x0f};
    memset(block, 0, WMMT4_CARD_BLOCK_SIZE); /* the byte after the conditions and key B read as 0 */
    memcpy(block, Wmmt4CardKeyA, sizeof(Wmmt4CardKeyA));
    memcpy(block + sizeof(Wmmt4CardKeyA), has_value_block(version) ? valueBlockConditions : accessCodeConditions, 3);
}

const char *wmmt4_card_sector(const Wmmt4CardTables *tables, const Wmmt4Card *card, Wmmt4CardSector *sector)
{
    const char *refusal = wmmt4_card_refusal(tables, card);
    if (refusal)
        return refusal;
    unsigned version;
    uint32_t cardId;
    wmmt4_card_id(tables, card->accessCode, &version, &cardId);

    /* Block 0: UID, its check byte, then 88 04 00 as on both real cards.
     * (The reader reports SAK 08; the card stores 88 here.) */
    uint8_t *block = sector->blocks[0];
    memcpy(block, card->uid, WMMT4_CARD_UID_SIZE);
    block[4] = xor_of_bytes(card->uid, WMMT4_CARD_UID_SIZE);
    block[5] = 0x88;
    block[6] = 0x04;
    block[7] = 0x00;
    maker_bytes(card, block + 8);

    /* Block 1: 00 02, "NBGIC" and the version, then 8 enciphered bytes:
     * the card ID, a 16-bit and an 8-bit value (both 0 on the real cards),
     * and the XOR of those seven bytes. */
    block = sector->blocks[1];
    block[0] = 0x00;
    block[1] = 0x02;
    memcpy(block + 2, "NBGIC", 5);
    block[7] = (uint8_t)('0' + version);
    uint8_t *secret = block + 8;
    memset(secret, 0, WMMT4_BLOWFISH_BLOCK_SIZE);
    secret[0] = (uint8_t)cardId;
    secret[1] = (uint8_t)(cardId >> 8);
    secret[2] = (uint8_t)(cardId >> 16);
    secret[3] = (uint8_t)(cardId >> 24);
    secret[7] = xor_of_bytes(secret, 7);
    Wmmt4Blowfish cipher;
    wmmt4_blowfish_init(&cipher, tables->keys[version], WMMT4_CARD_KEY_SIZE);
    wmmt4_blowfish_encrypt(&cipher, secret);

    fill_block2(card, version, sector->blocks[2]);
    fill_block3(version, sector->blocks[3]);
    return NULL;
}

const char *wmmt4_card_from_sector(const Wmmt4CardTables *tables, const Wmmt4CardSector *read, uint8_t sak,
                                   Wmmt4Card *card)
{
    const uint8_t *block = read->blocks[1];
    if (block[0] != 0x00 || block[1] != 0x02 || memcmp(block + 2, "NBGIC", 5) != 0 || block[7] < '0' ||
        block[7] > '9')
        return "block 1 does not start with 00 02 NBGIC and a version";
    const unsigned version = (unsigned)(block[7] - '0');
    if (!version_is_read(version))
        return "WMMT4 does not read this version of card";

    uint8_t secret[WMMT4_BLOWFISH_BLOCK_SIZE];
    memcpy(secret, block + 8, sizeof(secret));
    Wmmt4Blowfish cipher;
    wmmt4_blowfish_init(&cipher, tables->keys[version], WMMT4_CARD_KEY_SIZE);
    wmmt4_blowfish_decrypt(&cipher, secret);
    const bool secretUsable = xor_of_bytes(secret, 7) == secret[7] && secret[4] == 0 && secret[5] == 0 &&
                              secret[6] == 0;
    const uint32_t cardId = little_endian(secret);
    if (!secretUsable)
        return "the enciphered bytes of block 1 do not check out";

    memcpy(card->uid, read->blocks[0], WMMT4_CARD_UID_SIZE);
    memcpy(card->manufacturerData, read->blocks[0] + 8, WMMT4_CARD_MANUFACTURER_DATA_SIZE);
    card->hasManufacturerData = true;
    card->sak = sak;
    if (!wmmt4_card_access_code(tables, version, cardId, card->accessCode))
        return "no access code can be made from the card ID";

    Wmmt4CardSector made;
    const char *refusal = wmmt4_card_sector(tables, card, &made);
    if (refusal)
        return refusal;
    const bool same = memcmp(made.blocks, read->blocks, 3 * WMMT4_CARD_BLOCK_SIZE) == 0 &&
                      memcmp(made.blocks[3] + WMMT4_CARD_SECTOR_KEY_SIZE, read->blocks[3] + WMMT4_CARD_SECTOR_KEY_SIZE,
                             WMMT4_CARD_BLOCK_SIZE - WMMT4_CARD_SECTOR_KEY_SIZE) == 0;
    if (!same)
        return "a card file would not give the same sector 0";
    return NULL;
}

/* ---- A new card ---- */

static bool uid_is_used(const Wmmt4CardFolder *others, const uint8_t *uid)
{
    for (size_t i = 0; others && i < others->count; ++i) {
        if (!others->files[i].refusal && memcmp(others->files[i].card.uid, uid, WMMT4_CARD_UID_SIZE) == 0)
            return true;
    }
    return false;
}

static bool access_code_is_used(const Wmmt4CardFolder *others, const char *accessCode)
{
    for (size_t i = 0; others && i < others->count; ++i) {
        if (!others->files[i].refusal && strcmp(others->files[i].card.accessCode, accessCode) == 0)
            return true;
    }
    return false;
}

void wmmt4_card_issue(const Wmmt4CardTables *tables, Wmmt4CardRandom random,
                      const Wmmt4CardFolder *others, Wmmt4Card *card)
{
    bool usable;
    do {
        uint32_t number = random();
        for (int i = 0; i < WMMT4_CARD_UID_SIZE; ++i)
            card->uid[i] = (uint8_t)(number >> (8 * i));
        usable = card->uid[0] != CASCADE_TAG && card->uid[0] != RANDOM_ID_TAG && !uid_is_used(others, card->uid);
    } while (!usable);

    do {
        usable = wmmt4_card_access_code(tables, WMMT4_CARD_ISSUED_VERSION, random(), card->accessCode) &&
                 !access_code_is_used(others, card->accessCode);
    } while (!usable);

    /* Random but for the last byte, which is 11 on every real card read (the
     * rest is a guess). */
    uint32_t low = random();
    uint32_t high = random();
    for (int i = 0; i < 4; ++i)
        card->manufacturerData[i] = (uint8_t)(low >> (8 * i));
    for (int i = 0; i < 3; ++i)
        card->manufacturerData[4 + i] = (uint8_t)(high >> (8 * i));
    card->manufacturerData[7] = 0x11;
    card->hasManufacturerData = true;
    card->sak = WMMT4_CARD_SAK_MIFARE_1K;
}

/* ---- The card file ---- */

static int hex_value(char letter)
{
    if (letter >= '0' && letter <= '9')
        return letter - '0';
    letter = (char)toupper((unsigned char)letter);
    if (letter >= 'A' && letter <= 'F')
        return letter - 'A' + 10;
    return -1;
}

static bool is_blank(char letter)
{
    return letter == ' ' || letter == '\t' || letter == '\r';
}

static bool parse_hex(const char *value, size_t size, uint8_t *bytes, size_t count)
{
    if (size != count * 2)
        return false;
    for (size_t i = 0; i < count; ++i) {
        int high = hex_value(value[i * 2]);
        int low = hex_value(value[i * 2 + 1]);
        if (high < 0 || low < 0)
            return false;
        bytes[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

static const char *parse_uid(const char *value, size_t size, Wmmt4Card *card)
{
    if (!parse_hex(value, size, card->uid, WMMT4_CARD_UID_SIZE))
        return "uid is not 8 hexadecimal digits";
    return NULL;
}

static const char *parse_manufacturer_data(const char *value, size_t size, Wmmt4Card *card)
{
    if (!parse_hex(value, size, card->manufacturerData, WMMT4_CARD_MANUFACTURER_DATA_SIZE))
        return "manufacturer_data is not 16 hexadecimal digits";
    card->hasManufacturerData = true;
    return NULL;
}

static const char *parse_sak(const char *value, size_t size, Wmmt4Card *card)
{
    uint8_t sak;
    if (!parse_hex(value, size, &sak, 1))
        return "sak is not 2 hexadecimal digits";
    if (sak != WMMT4_CARD_SAK_MIFARE_1K && sak != WMMT4_CARD_SAK_88)
        return "sak is neither 08 nor 88";
    card->sak = sak;
    return NULL;
}

static bool is_name(const char *text, size_t size, const char *name)
{
    return size == strlen(name) && memcmp(text, name, size) == 0;
}

static const char *parse_access_code(const char *value, size_t size, Wmmt4Card *card)
{
    if (size != WMMT4_CARD_ACCESS_CODE_SIZE)
        return "access_code is not 20 digits";
    memcpy(card->accessCode, value, size);
    card->accessCode[size] = 0;
    return NULL;
}

const char *wmmt4_card_parse(const char *text, Wmmt4Card *card)
{
    bool hasUid = false;
    bool hasAccessCode = false;
    bool hasSak = false;
    card->hasManufacturerData = false;
    card->sak = WMMT4_CARD_SAK_MIFARE_1K;
    if (strncmp(text, "\xef\xbb\xbf", 3) == 0) /* a byte order mark some editors add */
        text += 3;

    while (*text) {
        const char *end = strchr(text, '\n');
        const char *next = end ? end + 1 : text + strlen(text);
        if (!end)
            end = next;
        while (text < end && is_blank(*text))
            ++text;
        while (end > text && is_blank(end[-1]))
            --end;
        if (text == end) {
            text = next;
            continue;
        }

        const char *equals = memchr(text, '=', (size_t)(end - text));
        if (!equals)
            return "a line of the card file is not name=value";
        const char *nameEnd = equals;
        while (nameEnd > text && is_blank(nameEnd[-1]))
            --nameEnd;
        const char *value = equals + 1;
        while (value < end && is_blank(*value))
            ++value;
        size_t nameSize = (size_t)(nameEnd - text);
        size_t valueSize = (size_t)(end - value);

        const char *refusal;
        if (is_name(text, nameSize, uidName)) {
            if (hasUid)
                return "the card file has uid twice";
            hasUid = true;
            refusal = parse_uid(value, valueSize, card);
        } else if (is_name(text, nameSize, accessCodeName)) {
            if (hasAccessCode)
                return "the card file has access_code twice";
            hasAccessCode = true;
            refusal = parse_access_code(value, valueSize, card);
        } else if (is_name(text, nameSize, manufacturerDataName)) {
            if (card->hasManufacturerData)
                return "the card file has manufacturer_data twice";
            refusal = parse_manufacturer_data(value, valueSize, card);
        } else if (is_name(text, nameSize, sakName)) {
            if (hasSak)
                return "the card file has sak twice";
            hasSak = true;
            refusal = parse_sak(value, valueSize, card);
        } else {
            return "the card file has a line that is not uid, access_code, manufacturer_data or sak";
        }
        if (refusal)
            return refusal;
        text = next;
    }

    if (!hasUid)
        return "the card file has no uid";
    if (!hasAccessCode)
        return "the card file has no access_code";
    return NULL;
}

void wmmt4_card_format(const Wmmt4Card *card, char *text, size_t size)
{
    int used = snprintf(text, size, "%s=%02X%02X%02X%02X\n%s=%s\n", uidName, card->uid[0], card->uid[1],
                        card->uid[2], card->uid[3], accessCodeName, card->accessCode);
    if (card->hasManufacturerData && used >= 0 && (size_t)used < size) {
        const uint8_t *data = card->manufacturerData;
        used += snprintf(text + used, size - (size_t)used, "%s=%02X%02X%02X%02X%02X%02X%02X%02X\n",
                         manufacturerDataName, data[0], data[1], data[2], data[3], data[4], data[5], data[6],
                         data[7]);
    }
    if (used >= 0 && (size_t)used < size)
        snprintf(text + used, size - (size_t)used, "%s=%02X\n", sakName, card->sak);
}

bool wmmt4_card_file_number(const char *name, unsigned *number)
{
    const size_t startSize = strlen(fileNameStart);
    for (size_t i = 0; i < startSize; ++i) {
        if (tolower((unsigned char)name[i]) != fileNameStart[i])
            return false;
    }

    const char *digits = name + startSize;
    size_t count = 0;
    unsigned value = 0;
    while (isdigit((unsigned char)digits[count])) {
        if (count == 9)
            return false;
        value = value * 10 + (unsigned)(digits[count] - '0');
        ++count;
    }
    /* Two digits up to 99. A longer number has no leading zero. */
    if (count < 2 || (count > 2 && digits[0] == '0'))
        return false;

    const char *end = digits + count;
    if (strlen(end) != strlen(fileNameEnd))
        return false;
    for (size_t i = 0; fileNameEnd[i]; ++i) {
        if (tolower((unsigned char)end[i]) != fileNameEnd[i])
            return false;
    }
    *number = value;
    return true;
}

void wmmt4_card_file_name(unsigned number, char name[WMMT4_CARD_FILE_NAME_SIZE])
{
    snprintf(name, WMMT4_CARD_FILE_NAME_SIZE, "%s%02u%s", fileNameStart, number, fileNameEnd);
}

const char *wmmt4_card_read_file(const Wmmt4CardTables *tables, const char *path, Wmmt4Card *card)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return "the card file cannot be opened";
    char text[CARD_FILE_LIMIT + 1];
    size_t size = fread(text, 1, sizeof(text), file);
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed)
        return "the card file cannot be read";
    if (size > CARD_FILE_LIMIT)
        return "the card file is too long";
    if (memchr(text, 0, size))
        return "the card file is not text";
    text[size] = 0;

    const char *refusal = wmmt4_card_parse(text, card);
    if (refusal)
        return refusal;
    return wmmt4_card_refusal(tables, card);
}

const char *wmmt4_card_write_file(const char *path, const Wmmt4Card *card)
{
    FILE *file = fopen(path, "rb");
    if (file) {
        fclose(file);
        return "a card file of that name is already there";
    }
    file = fopen(path, "w");
    if (!file)
        return "the card file cannot be made";
    char text[CARD_FILE_LIMIT];
    wmmt4_card_format(card, text, sizeof(text));
    bool written = fputs(text, file) >= 0;
    if (fclose(file) != 0 || !written)
        return "the card file cannot be written";
    return NULL;
}

/* ---- The folder ---- */

const char *wmmt4_card_folder_read(const Wmmt4CardTables *tables, const char *path, Wmmt4CardFolder *folder)
{
    folder->files = NULL;
    folder->count = 0;
    DIR *directory = opendir(path);
    if (!directory)
        return NULL;

    const char *refusal = NULL;
    struct dirent *entry;
    while (!refusal && (entry = readdir(directory)) != NULL) {
        unsigned number;
        if (!wmmt4_card_file_number(entry->d_name, &number))
            continue;
        Wmmt4CardFile *files = realloc(folder->files, (folder->count + 1) * sizeof(*files));
        if (!files) {
            refusal = "out of memory while reading the card folder";
            continue;
        }
        folder->files = files;

        char filePath[1024];
        Wmmt4CardFile *file = &folder->files[folder->count];
        memset(file, 0, sizeof(*file));
        file->number = number;
        if ((size_t)snprintf(filePath, sizeof(filePath), "%s/%s", path, entry->d_name) >= sizeof(filePath))
            file->refusal = "the path of the card file is too long";
        else
            file->refusal = wmmt4_card_read_file(tables, filePath, &file->card);
        ++folder->count;
    }
    closedir(directory);
    if (refusal)
        wmmt4_card_folder_free(folder);
    return refusal;
}

void wmmt4_card_folder_free(Wmmt4CardFolder *folder)
{
    free(folder->files);
    folder->files = NULL;
    folder->count = 0;
}

unsigned wmmt4_card_folder_next_number(const Wmmt4CardFolder *folder)
{
    unsigned next = 0;
    for (size_t i = 0; i < folder->count; ++i) {
        if (folder->files[i].number >= next)
            next = folder->files[i].number + 1;
    }
    return next;
}
