#ifndef SEGAAPI_FX8010_H
#define SEGAAPI_FX8010_H

#include <stddef.h>
#include <stdint.h>

/*
 * Minimal FX8010 (EMU10K2 / Audigy) DSP interpreter for the PTXT programs that ship
 * in the game's Creative driver modules (disk9/ssound/.../ssound). Values are
 * signed 1.31 fixed point; the program runs once per 48 kHz sample frame.
 */

typedef struct Fx8010Program Fx8010Program;

enum
{
    FX8010_MACS,
    FX8010_MACS1,
    FX8010_MACW,
    FX8010_MACW1,
    FX8010_MACINTS,
    FX8010_MACINTW,
    FX8010_ACC3,
    FX8010_MACMV,
    FX8010_ANDXOR,
    FX8010_TSTNEG,
    FX8010_LIMIT,
    FX8010_LIMITN,
    FX8010_LOG,
    FX8010_EXP,
    FX8010_INTERP,
    FX8010_SKIP
};

/* Read the bytes of a defined symbol from an i386 ELF relocatable (.ko). free() the result. */
void *fx8010ReadKoSymbol(const char *path, const char *symbol, size_t *size);

/*
 * Load the PTXT program stored in <symbol> (an m_FXProgramText) of a .ko file.
 * stubsPerPort lists how many input stubs each input port feeds (the PTXT does not
 * record it); NULL means one stub per port. Returns NULL on failure.
 */
Fx8010Program *fx8010Load(const char *koPath, const char *symbol, const int *stubsPerPort, int portCount);
void fx8010Free(Fx8010Program *program);

int fx8010InputCount(const Fx8010Program *program);
int fx8010OutputCount(const Fx8010Program *program);

/* Write a program GPR (0x8000 | index), the way the driver's parameter setters do. */
void fx8010SetGpr(Fx8010Program *program, uint16_t vgpr, int32_t value);
int32_t fx8010GetGpr(const Fx8010Program *program, uint16_t vgpr);
void fx8010SetGprFloat(Fx8010Program *program, uint16_t vgpr, double value);
/* Point a TRAM line (given by its data GPR) at an offset in samples. */
void fx8010SetTramAddress(Fx8010Program *program, uint16_t dataVgpr, int samples);
/*
 * Rewrite one instruction, as the driver does to switch a program's behaviour. Operands are
 * 0x8000 | GPR or 0x2000 | constant. Returns 0 and changes nothing if one cannot be used.
 */
int fx8010SetInstruction(
    Fx8010Program *program, unsigned int number, uint8_t op, uint16_t r, uint16_t a, uint16_t x, uint16_t y);
/* Clear all delay memory (TRAM). */
void fx8010ClearTram(Fx8010Program *program);

/* Run frames: in = frames * inputCount values, out = frames * outputCount values (1.31). */
void fx8010Run(Fx8010Program *program, const int32_t *in, int32_t *out, unsigned int frames);

int32_t fx8010FloatToFixed(double value);

#endif
