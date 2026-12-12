#pragma once

/* Finds the frames that take too long and logs what the game did during them:
 * file opens and reads, shader and texture uploads, the swap and the frame
 * limiter's wait. Off unless frameStall_init gets a threshold. */

#include <stdint.h>
#include "frameStallReport.h"

/* thresholdMs 0 turns it off. */
void frameStall_init(unsigned thresholdMs);

/* Around a piece of work: started = frameStall_begin(); ... frameStall_end(kind,
 * started, bytes, name). begin returns 0 while it is off, and end then does
 * nothing. name may be NULL. */
uint64_t frameStall_begin(void);
void frameStall_end(StallKind kind, uint64_t started, uint64_t bytes, const char *name);

/* At each present, on the thread that presents: closes the frame. */
void frameStall_onPresent(void);
