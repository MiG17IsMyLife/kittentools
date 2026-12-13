#pragma once

#include <stdbool.h>
#include <stdint.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void initFpsLimiter(int _fpsNum, int _fpsDen, bool busyWait);
void fpsLimiter();
uint64_t fpsLimiterVideoSyncCount(void);
void fpsLimiterWaitVideoSync(uint64_t frame);
void fpsLimiterWaitNextVideoSync(void);
/* KITTEN_FRAMETIME_LOG=<file>: per-present timings. */
void frameTimeLog_beforeSwap(void);
void frameTimeLog_afterSwap(void);
