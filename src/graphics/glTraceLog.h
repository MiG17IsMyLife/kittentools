#pragma once

/* The last framebuffer, texture and fence operations of each thread, kept in
 * memory and written out when the process crashes (glTrace.c). This part holds
 * the records and turns them into text; it is free of Windows so the tests
 * can build it. */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    GLT_GEN_FRAMEBUFFER,      /* a = first name, b = how many */
    GLT_BIND_FRAMEBUFFER,     /* a = target, b = framebuffer */
    GLT_ATTACH_TEXTURE,       /* a = framebuffer, b = attachment, c = texture, d = level */
    GLT_ATTACH_RENDERBUFFER,  /* a = framebuffer, b = attachment, c = renderbuffer */
    GLT_DELETE_FRAMEBUFFER,   /* a = framebuffer */
    GLT_EMPTY_TEXTURE,        /* glTexImage2D without pixels: a = texture, b = level, c = width, d = height */
    GLT_DELETE_TEXTURE,       /* a = texture */
    GLT_RENDERBUFFER_STORAGE, /* a = internal format, b = width, c = height */
    GLT_DELETE_RENDERBUFFER,  /* a = renderbuffer */
    GLT_SET_FENCE,            /* a = fence */
    GLT_FINISH_FENCE,         /* a = fence */
    GLT_FINISH,
    GLT_CLEAR,                /* a = mask, b = draw framebuffer */
    GLT_OP_COUNT
} GlTraceOp;

typedef struct {
    uint64_t ticks;
    uint32_t thread;
    uint32_t context;
    uint32_t op;
    uint32_t args[4];
} GlTraceEntry;

#define GL_TRACE_RING_SIZE 1024

/* One thread's records; the newest overwrite the oldest. */
typedef struct {
    GlTraceEntry entries[GL_TRACE_RING_SIZE];
    uint32_t written; /* how many were ever added */
} GlTraceRing;

void glTraceRing_add(GlTraceRing *ring, const GlTraceEntry *entry);
/* Copies what the ring still holds, oldest first; returns how many. */
size_t glTraceRing_copy(const GlTraceRing *ring, GlTraceEntry *out);

void glTrace_sortByTime(GlTraceEntry *entries, size_t count);
/* "   -12.345 ms thread 36160 context 00010003 clear mask 0x4500, framebuffer 7".
 * The time is relative to "now". Returns what snprintf returns. */
int glTrace_formatEntry(char *out, size_t size, const GlTraceEntry *entry, uint64_t now, uint64_t ticksPerSecond);
