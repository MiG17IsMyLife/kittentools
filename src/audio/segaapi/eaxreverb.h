#ifndef SEGAAPI_EAXREVERB_H
#define SEGAAPI_EAXREVERB_H

#include "fx8010.h"

/*
 * Port of the Creative ReverbEax4Full parameter setters (ctaudfx.ko): turns EAX 4 reverb
 * parameters into the GPR values and TRAM taps of the plugin's FX8010 program.
 * Not ported: the driver's glitchless ramping (values are written directly).
 */

typedef struct
{
    double roomHF;       /* dB */
    double decay;        /* s */
    double hfRatio;
    double reflLevel;    /* dB */
    double reflDelay;    /* ms */
    double lateLevel;    /* dB */
    double revDelay;     /* ms */
    double size;         /* m */
    double diffusion;    /* % */
    double airAbsHF;     /* dB */
    double hfCutoff;     /* Hz */
    double modRate;      /* Hz */
    double modDepth;     /* % */
    int decayHFLimit;
    double echoDepth;    /* % */
    double echoRate;     /* Hz */
    double roomLF;       /* dB */
    double lfCutoff;     /* Hz */
    double lfRatio;
    double reflPanAzimuth, reflPanDivergence; /* degrees, % */
    double revPanAzimuth, revPanDivergence;
} EaxReverbParams;

#define EAX_ENVIRONMENT_COUNT_MAX 32

typedef struct
{
    EaxReverbParams params;
    double room; /* linear FX slot level from the preset's Room (applied outside the plugin) */
} EaxEnvironment;

/* EAX "Generic", the plugin's default parameter set. */
void eaxReverbDefaults(EaxReverbParams *params);

/*
 * Read the driver's EAXPresets table (ha10kx.ko, 0x60 bytes per environment).
 * Returns the number of environments read (0 on failure).
 */
int eaxReverbLoadPresets(const char *ha10kxPath, EaxEnvironment *out, int maxCount);

/* The ReverbEax4Full program's input stub layout (2 ports, 1 stub each). */
#define EAX_REVERB_PROGRAM_SYMBOL "_ZN14ReverbEax4Full15m_FXProgramTextE"
#define EAX_REVERB_OUTPUTS 9 /* LF, RF, LR, RR, LS, RS, C, CR, Middle */

/*
 * False when the high frequencies would outlast the decay time: the driver's damping
 * coefficients for that case are unknown.
 */
int eaxReverbSupported(const EaxReverbParams *params);

/* Compute and write every GPR / tap the driver sets for these parameters. */
void eaxReverbApply(Fx8010Program *program, const EaxReverbParams *params);

#endif
