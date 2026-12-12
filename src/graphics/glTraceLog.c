#include <stdio.h>
#include <stdlib.h>
#include "glTraceLog.h"

void glTraceRing_add(GlTraceRing *ring, const GlTraceEntry *entry)
{
    ring->entries[ring->written % GL_TRACE_RING_SIZE] = *entry;
    ring->written++;
}

size_t glTraceRing_copy(const GlTraceRing *ring, GlTraceEntry *out)
{
    uint32_t written = ring->written;
    size_t kept = written < GL_TRACE_RING_SIZE ? written : GL_TRACE_RING_SIZE;
    uint32_t oldest = written - (uint32_t)kept;
    for (size_t i = 0; i < kept; i++)
        out[i] = ring->entries[(oldest + i) % GL_TRACE_RING_SIZE];
    return kept;
}

static int earlier_first(const void *left, const void *right)
{
    uint64_t a = ((const GlTraceEntry *)left)->ticks;
    uint64_t b = ((const GlTraceEntry *)right)->ticks;
    if (a < b)
        return -1;
    return a > b ? 1 : 0;
}

void glTrace_sortByTime(GlTraceEntry *entries, size_t count)
{
    qsort(entries, count, sizeof(entries[0]), earlier_first);
}

static int format_operation(char *out, size_t size, const GlTraceEntry *entry)
{
    const uint32_t *a = entry->args;
    switch ((GlTraceOp)entry->op)
    {
    case GLT_GEN_FRAMEBUFFER:
        return snprintf(out, size, "gen framebuffer %u (%u made)", a[0], a[1]);
    case GLT_BIND_FRAMEBUFFER:
        return snprintf(out, size, "bind framebuffer %u (target 0x%04x)", a[1], a[0]);
    case GLT_ATTACH_TEXTURE:
        return snprintf(out, size, "framebuffer %u attachment 0x%04x = texture %u level %u", a[0], a[1], a[2], a[3]);
    case GLT_ATTACH_RENDERBUFFER:
        return snprintf(out, size, "framebuffer %u attachment 0x%04x = renderbuffer %u", a[0], a[1], a[2]);
    case GLT_DELETE_FRAMEBUFFER:
        return snprintf(out, size, "delete framebuffer %u", a[0]);
    case GLT_EMPTY_TEXTURE:
        return snprintf(out, size, "empty texture %u level %u, %ux%u", a[0], a[1], a[2], a[3]);
    case GLT_DELETE_TEXTURE:
        return snprintf(out, size, "delete texture %u", a[0]);
    case GLT_RENDERBUFFER_STORAGE:
        return snprintf(out, size, "renderbuffer storage format 0x%04x, %ux%u", a[0], a[1], a[2]);
    case GLT_DELETE_RENDERBUFFER:
        return snprintf(out, size, "delete renderbuffer %u", a[0]);
    case GLT_SET_FENCE:
        return snprintf(out, size, "set fence %u", a[0]);
    case GLT_FINISH_FENCE:
        return snprintf(out, size, "finish fence %u", a[0]);
    case GLT_FINISH:
        return snprintf(out, size, "finish");
    case GLT_CLEAR:
        return snprintf(out, size, "clear mask 0x%x, framebuffer %u", a[0], a[1]);
    case GLT_OP_COUNT:
        break;
    }
    return snprintf(out, size, "operation %u", entry->op);
}

int glTrace_formatEntry(char *out, size_t size, const GlTraceEntry *entry, uint64_t now, uint64_t ticksPerSecond)
{
    char operation[128];
    format_operation(operation, sizeof(operation), entry);
    /* Microseconds before "now"; a record made after it shows as 0. */
    uint64_t ago = now > entry->ticks ? (now - entry->ticks) * 1000000 / ticksPerSecond : 0;
    return snprintf(out, size, "%10.3f ms thread %u context %08x %s", -(double)ago / 1000.0, entry->thread,
                    entry->context, operation);
}
