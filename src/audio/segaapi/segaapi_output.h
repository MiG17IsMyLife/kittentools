#ifndef SEGAAPI_OUTPUT_H
#define SEGAAPI_OUTPUT_H

#include <stdbool.h>
#include <stddef.h>

/* Writes 48 kHz frames of FL, FR, FC, LFE, RL, RR. `seconds` is when the device asked for them. */
typedef void (*SegaapiRender)(float *interleaved, size_t frames, double seconds);

/* Calls `render` on the audio thread until segaapiOutputStop returns. */
bool segaapiOutputStart(SegaapiRender render);
void segaapiOutputStop(void);
/* The clock of the `seconds` passed to `render`. */
double segaapiOutputSeconds(void);

#endif
