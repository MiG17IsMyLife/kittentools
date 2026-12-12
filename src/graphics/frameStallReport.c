#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "frameStallReport.h"

void stallBucket_add(StallBucket *bucket, StallKind kind, uint64_t ticks, uint64_t bytes, const char *name)
{
    StallTally *tally = &bucket->kinds[kind];
    tally->count++;
    tally->ticks += ticks;
    tally->bytes += bytes;
    bool slowest = tally->count == 1 || ticks > tally->slowestTicks;
    if (!slowest)
        return;
    tally->slowestTicks = ticks;
    snprintf(tally->slowest, sizeof(tally->slowest), "%s", name ? name : "");
}

static unsigned to_ms(uint64_t ticks, uint64_t ticksPerSecond)
{
    return (unsigned)(ticks * 1000 / ticksPerSecond);
}

/* Bytes as "512 B", "40 KB" or "12.5 MB". */
static void format_bytes(char *out, size_t size, uint64_t bytes)
{
    if (bytes < 1024)
        snprintf(out, size, "%" PRIu64 " B", bytes);
    else if (bytes < 1024 * 1024)
        snprintf(out, size, "%" PRIu64 " KB", bytes / 1024);
    else
        snprintf(out, size, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

/* "files 3 opens 420 ms (slowest data/Course/x 400 ms), 12 reads 8.0 MB 30 ms" */
static size_t format_files(char *out, size_t size, const StallBucket *bucket, uint64_t ticksPerSecond)
{
    const StallTally *opens = &bucket->kinds[STALL_FILE_OPEN];
    const StallTally *reads = &bucket->kinds[STALL_FILE_READ];
    char readBytes[24];
    format_bytes(readBytes, sizeof(readBytes), reads->bytes);
    int written;
    if (opens->count > 0)
        written = snprintf(out, size, "files %u opens %u ms (slowest %s %u ms), %u reads %s %u ms",
                           opens->count, to_ms(opens->ticks, ticksPerSecond), opens->slowest,
                           to_ms(opens->slowestTicks, ticksPerSecond), reads->count, readBytes,
                           to_ms(reads->ticks, ticksPerSecond));
    else
        written = snprintf(out, size, "files 0 opens, %u reads %s %u ms", reads->count, readBytes,
                           to_ms(reads->ticks, ticksPerSecond));
    return written < 0 ? 0 : (size_t)written;
}

int frameStall_formatReport(char *out, size_t size, uint64_t intervalTicks, uint64_t ticksPerSecond,
                            const StallBucket *presenter, const StallBucket *others)
{
    uint64_t counted = 0;
    for (int kind = 0; kind < STALL_KIND_COUNT; kind++)
        counted += presenter->kinds[kind].ticks;
    uint64_t other = intervalTicks > counted ? intervalTicks - counted : 0;

    char presenterFiles[256];
    char otherFiles[256];
    char textureBytes[24];
    format_files(presenterFiles, sizeof(presenterFiles), presenter, ticksPerSecond);
    format_files(otherFiles, sizeof(otherFiles), others, ticksPerSecond);
    const StallTally *shaders = &presenter->kinds[STALL_SHADER];
    const StallTally *textures = &presenter->kinds[STALL_TEXTURE];
    format_bytes(textureBytes, sizeof(textureBytes), textures->bytes);

    return snprintf(out, size,
                    "slow frame %u ms: %s; shaders %u %u ms; textures %u (about %s) %u ms; "
                    "swap %u ms; wait %u ms; other %u ms | other threads: %s; shaders %u %u ms",
                    to_ms(intervalTicks, ticksPerSecond), presenterFiles, shaders->count,
                    to_ms(shaders->ticks, ticksPerSecond), textures->count, textureBytes,
                    to_ms(textures->ticks, ticksPerSecond),
                    to_ms(presenter->kinds[STALL_SWAP].ticks, ticksPerSecond),
                    to_ms(presenter->kinds[STALL_WAIT].ticks, ticksPerSecond), to_ms(other, ticksPerSecond),
                    otherFiles, others->kinds[STALL_SHADER].count,
                    to_ms(others->kinds[STALL_SHADER].ticks, ticksPerSecond));
}
