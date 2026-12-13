#pragma once

/* Records the framebuffer, texture and fence operations of each thread and
 * writes the last of them out when the process crashes, to see the order in
 * which threads that share GL objects used them. Records nothing until
 * glTrace_enable is called. */

#include <stdio.h>
#include <stdint.h>
#include "glTraceLog.h"

void glTrace_enable(void);

void glTrace_record(GlTraceOp op, uint32_t a, uint32_t b, uint32_t c, uint32_t d);

/* What this thread bound last, so later records can name it. The texture is
 * the one bound last on any unit, which is the one glTexImage2D acts on
 * unless the game changed the active unit in between. */
void glTrace_noteDrawFramebuffer(uint32_t framebuffer);
void glTrace_noteTexture(uint32_t texture);
uint32_t glTrace_drawFramebuffer(void);
uint32_t glTrace_texture(void);

/* For the crash handler, before glTrace_write: keeps where each other thread with records was. */
void glTrace_snapshotOtherThreads(void);

/* For the crash handler: every thread's records, oldest first. Takes no lock. */
void glTrace_write(FILE *out);
