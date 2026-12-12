#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* What the game that has the reader sets for it. Empty or NULL strings take the reader's defaults. */
typedef struct
{
    const char *cardDir;       /* folder of the card files, relative to the game folder ("cards") */
    const char *cardFile;      /* the card that goes into the reader ("card.bin") */
    bool autoInsert;           /* insert the card whenever the game asks for one */
    bool speedEmulation;       /* reading and writing take as long as on the cabinet's reader */
    bool readWaitsForCard;     /* a read with no card inside waits for one (WMMT4), see the read command */
    const char *printFontFile; /* font file to load for the print images */
    const char *printFontName; /* font of the print images ("MS Gothic") */
    const char *printTemplate; /* blank card to print onto: an image, or a folder of them */
} NamcoCardReaderSettings;

/* Fills in the settings as they are now. The reader asks each time it needs one. */
typedef void (*NamcoCardReaderSettingsSource)(NamcoCardReaderSettings *settings);

/* Name the settings of the game that attaches the reader, before it attaches it. */
void namcoCardReaderSetSettingsSource(NamcoCardReaderSettingsSource source);
NamcoCardReaderSettings namcoCardReaderSettings(void);

int namcoCardReaderInit(void);
ssize_t namcoCardReaderRead(int fd, void *buf, size_t count);
ssize_t namcoCardReaderWrite(int fd, const void *buf, size_t count);
int namcoCardReaderIoctl(int fd, unsigned long request, void *data);
int namcoCardReaderClose(int fd);
bool namcoCardReaderReadReady(int fd);
/* The player pushes the card into the slot. The game's input code calls this once per press of
 * whatever it has bound to inserting the card. */
void namcoCardReaderRequestInsert(void);
