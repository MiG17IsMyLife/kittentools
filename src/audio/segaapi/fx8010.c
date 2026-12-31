#include "fx8010.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * TRAM: each frame the read lines load their data GPR, the program runs, the write lines
 * store, then the bank base decrements, so offset r hears offset w r - w frames later.
 * A line's address GPR (data GPR + 1) holds samples << 11.
 */

#define GPR_COUNT 0x1000
#define CONST_BASE 0x1000
#define CONST_COUNT 64
#define INPUT_BASE (CONST_BASE + CONST_COUNT)
#define INPUT_COUNT 32
#define REG_COUNT (INPUT_BASE + INPUT_COUNT)
#define MAX_OUTPUTS 32

typedef struct
{
    uint8_t op;
    uint16_t a, x, y, r;
} Instr;

typedef struct
{
    uint8_t bank;
    uint8_t write;
    uint16_t data;
    uint16_t addr;
} TramLine;

struct Fx8010Program
{
    int32_t regs[REG_COUNT];
    Instr *code;
    unsigned int codeCount;
    TramLine *lines;
    unsigned int lineCount;
    int32_t *bank[2];
    uint32_t bankSize[2];
    uint32_t base[2];
    uint16_t outputs[MAX_OUTPUTS];
    int outputCount;
    int inputCount;
};

/* ha10kx ChipRevs (EMU10K2): virtual constant index -> physical register */
static const uint8_t constPhys[] = {
    0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xef, 0xee, 0xed, 0xc5, 0xec, 0xc6, 0xeb, 0xc7, 0xea,
    0xc8, 0xe9, 0xe8, 0xca, 0xc9, 0xe7, 0xd5, 0xe6, 0xe5, 0xe4, 0xe3, 0xcb, 0xcc, 0xe1,
    0xcd, 0xe0, 0xd3, 0xd4, 0xcf, 0xce, 0xe2, 0xd2, 0xd1, 0xd0};

/* physical constant register -> value; 0xca is one TRAM sample (0x800) on the 10K2 */
static int physValue(uint8_t phys, int32_t *value)
{
    static const struct
    {
        uint8_t phys;
        int32_t value;
    } table[] = {
        {0xc0, 0}, {0xc1, 1}, {0xc2, 2}, {0xc3, 3}, {0xc4, 4}, {0xc5, 8}, {0xc6, 0x10}, {0xc7, 0x20},
        {0xc8, 0x100}, {0xc9, 0x10000}, {0xca, 0x800}, {0xcb, 0x10000000}, {0xcc, 0x20000000},
        {0xcd, 0x40000000}, {0xce, INT32_MIN}, {0xcf, 0x7fffffff}, {0xd0, -1}, {0xd1, -2},
        {0xd2, -0x40000000}, {0xd3, 0x4f1bbcdc}, {0xd4, 0x5a7ef9db}, {0xd5, 0x00100000}};
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
    {
        if (table[i].phys == phys)
        {
            *value = table[i].value;
            return 1;
        }
    }
    return 0;
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

void *fx8010ReadKoSymbol(const char *path, const char *symbol, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        return NULL;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *elf = length > 0x34 ? malloc((size_t)length) : NULL;
    if (elf == NULL || fread(elf, 1, (size_t)length, file) != (size_t)length)
    {
        free(elf);
        fclose(file);
        return NULL;
    }
    fclose(file);

    void *result = NULL;
    if (memcmp(elf, "\x7f" "ELF\x01\x01", 6) == 0)
    {
        uint32_t shoff = le32(elf + 0x20);
        uint16_t shentsize = le16(elf + 0x2e);
        uint16_t shnum = le16(elf + 0x30);
        if (shentsize >= 40 && shoff + (uint64_t)shnum * shentsize <= (uint64_t)length)
        {
            for (uint16_t s = 0; s < shnum && result == NULL; s++)
            {
                const uint8_t *sh = elf + shoff + s * shentsize;
                if (le32(sh + 4) != 2) /* SHT_SYMTAB */
                    continue;
                uint32_t symOff = le32(sh + 0x10), symSize = le32(sh + 0x14), link = le32(sh + 0x18);
                if (link >= shnum || symOff + (uint64_t)symSize > (uint64_t)length)
                    continue;
                const uint8_t *strSh = elf + shoff + link * shentsize;
                uint32_t strOff = le32(strSh + 0x10), strSize = le32(strSh + 0x14);
                for (uint32_t i = 0; i + 16 <= symSize; i += 16)
                {
                    const uint8_t *sym = elf + symOff + i;
                    uint32_t name = le32(sym);
                    uint16_t shndx = le16(sym + 14);
                    if (name >= strSize || shndx == 0 || shndx >= shnum)
                        continue;
                    if (strcmp((const char *)elf + strOff + name, symbol) != 0)
                        continue;
                    const uint8_t *dataSh = elf + shoff + shndx * shentsize;
                    uint64_t start = (uint64_t)le32(dataSh + 0x10) + le32(sym + 4);
                    uint32_t count = le32(sym + 8);
                    if (le32(dataSh + 4) == 8 /* SHT_NOBITS */ || start + count > (uint64_t)length)
                        break;
                    result = malloc(count ? count : 1);
                    if (result != NULL)
                    {
                        memcpy(result, elf + start, count);
                        if (size != NULL)
                            *size = count;
                    }
                    break;
                }
            }
        }
    }
    free(elf);
    return result;
}

typedef struct
{
    const uint8_t *code, *gprs, *tram, *inp, *outp, *rsrc;
    uint32_t codeSize, gprsSize, tramSize, inpSize, outpSize, rsrcSize;
} PtxtChunks;

static void findChunks(const uint8_t *data, size_t offset, size_t end, PtxtChunks *chunks)
{
    while (offset + 8 <= end)
    {
        uint32_t size = be32(data + offset + 4);
        size_t body = offset + 8;
        if (body + size > end)
            break;
        if (memcmp(data + offset, "RIFX", 4) == 0 || memcmp(data + offset, "LIST", 4) == 0)
        {
            findChunks(data, body + 4, body + size, chunks);
        }
        else
        {
#define TAKE(tag, field)                                         \
    if (memcmp(data + offset, tag, 4) == 0 && chunks->field == NULL) \
    {                                                            \
        chunks->field = data + body;                             \
        chunks->field##Size = size;                              \
    }
            TAKE("code", code)
            TAKE("gprs", gprs)
            TAKE("tram", tram)
            TAKE("inp ", inp)
            TAKE("outp", outp)
            TAKE("rsrc", rsrc)
#undef TAKE
        }
        offset = body + size + (size & 1);
    }
}

int32_t fx8010FloatToFixed(double value)
{
    if (value >= 1.0)
        return 0x7fffffff;
    if (value <= -1.0)
        return INT32_MIN;
    return (int32_t)(value * 2147483648.0);
}

static int supportedOp(uint8_t op)
{
    return op <= FX8010_ACC3 || op == FX8010_TSTNEG || op == FX8010_INTERP;
}

static int operandIndex(uint16_t operand, int isResult, uint16_t *index)
{
    if (operand & 0x8000)
        *index = operand & 0xfff;
    else if ((operand & 0xe000) == 0x2000 && (operand & 0xfff) < sizeof(constPhys) && !isResult)
        *index = (uint16_t)(CONST_BASE + (operand & 0xfff));
    else
        return 0;
    return 1;
}

Fx8010Program *fx8010Load(const char *koPath, const char *symbol, const int *stubsPerPort, int portCount)
{
    size_t size = 0;
    uint8_t *data = fx8010ReadKoSymbol(koPath, symbol, &size);
    if (data == NULL)
        return NULL;

    PtxtChunks chunks;
    memset(&chunks, 0, sizeof(chunks));
    findChunks(data, 0, size, &chunks);
    Fx8010Program *program = NULL;
    if (chunks.code == NULL || chunks.gprs == NULL || chunks.tram == NULL || chunks.inp == NULL ||
        chunks.outp == NULL || chunks.rsrc == NULL || chunks.rsrcSize < 22)
        goto done;

    program = calloc(1, sizeof(*program));
    if (program == NULL)
        goto done;

    for (uint32_t i = 0; i + 6 <= chunks.gprsSize; i += 6)
        program->regs[be16(chunks.gprs + i) & 0xfff] = (int32_t)be32(chunks.gprs + i + 2);

    for (unsigned int c = 0; c < CONST_COUNT; c++)
    {
        int32_t value = 0;
        if (c < sizeof(constPhys) && physValue(constPhys[c], &value))
            program->regs[CONST_BASE + c] = value;
    }

    /* TRAM lines; the second bank starts where a write line restarts at offset 0 */
    program->bankSize[0] = be16(chunks.rsrc + 16);
    program->bankSize[1] = be32(chunks.rsrc + 18);
    program->lineCount = chunks.tramSize / 12;
    program->lines = calloc(program->lineCount ? program->lineCount : 1, sizeof(TramLine));
    if (program->lines == NULL)
        goto fail;
    int bank = 0, seen = 0;
    for (unsigned int i = 0; i < program->lineCount; i++)
    {
        const uint8_t *t = chunks.tram + i * 12;
        uint16_t v = be16(t);
        uint32_t offset = be32(t + 2);
        int write = (v >> 12) == 1;
        if (offset == 0 && seen && write)
            bank = 1;
        seen = 1;
        TramLine *line = &program->lines[i];
        line->bank = (uint8_t)bank;
        line->write = (uint8_t)write;
        line->data = v & 0xfff;
        line->addr = (uint16_t)((v & 0xfff) + 1);
        program->regs[line->addr] = (int32_t)(offset << 11);
    }
    for (int b = 0; b < 2; b++)
    {
        if (program->bankSize[b] == 0)
            program->bankSize[b] = 1;
        program->bank[b] = calloc(program->bankSize[b], sizeof(int32_t));
        if (program->bank[b] == NULL)
            goto fail;
    }

    /* input stubs: (instruction, field) pairs patched with the port's value */
    unsigned int stubCount = chunks.inpSize / 2;
    program->inputCount = stubsPerPort != NULL ? portCount : (int)stubCount;
    if (program->inputCount > INPUT_COUNT)
        goto fail;
    uint16_t *stubPort = malloc((stubCount ? stubCount : 1) * sizeof(uint16_t));
    if (stubPort == NULL)
        goto fail;
    {
        unsigned int k = 0;
        for (int port = 0; port < program->inputCount; port++)
        {
            int n = stubsPerPort != NULL ? stubsPerPort[port] : 1;
            for (int j = 0; j < n && k < stubCount; j++)
                stubPort[k++] = (uint16_t)port;
        }
        for (; k < stubCount; k++)
            stubPort[k] = 0xffff;
    }

    program->outputCount = (int)(chunks.outpSize / 4);
    if (program->outputCount > MAX_OUTPUTS)
    {
        free(stubPort);
        goto fail;
    }
    for (int o = 0; o < program->outputCount; o++)
        program->outputs[o] = be16(chunks.outp + o * 4) & 0xfff;

    program->codeCount = chunks.codeSize / 9;
    program->code = calloc(program->codeCount ? program->codeCount : 1, sizeof(Instr));
    if (program->code == NULL)
    {
        free(stubPort);
        goto fail;
    }
    for (unsigned int n = 0; n < program->codeCount; n++)
    {
        const uint8_t *c = chunks.code + n * 9;
        uint16_t field[4] = {be16(c + 1), be16(c + 3), be16(c + 5), be16(c + 7)}; /* A, X, Y, R */
        uint16_t index[4];
        for (int f = 0; f < 4; f++)
        {
            uint16_t v = field[f];
            uint16_t stubRef = (uint16_t)(((f + 1) << 13) | n);
            int stub = -1;
            for (unsigned int k = 0; k < stubCount; k++)
            {
                if (be16(chunks.inp + k * 2) == stubRef)
                {
                    stub = stubPort[k];
                    break;
                }
            }
            if (stub >= 0 && stub != 0xffff && f < 3)
                index[f] = (uint16_t)(INPUT_BASE + stub);
            else if (!operandIndex(v, f == 3, &index[f]))
            {
                free(stubPort);
                goto fail;
            }
        }
        uint8_t op = c[0] & 15;
        if (!supportedOp(op))
        {
            free(stubPort);
            goto fail; /* not used by the programs this is meant for */
        }
        program->code[n].op = op;
        program->code[n].a = index[0];
        program->code[n].x = index[1];
        program->code[n].y = index[2];
        program->code[n].r = index[3];
    }
    free(stubPort);
    goto done;

fail:
    fx8010Free(program);
    program = NULL;
done:
    free(data);
    return program;
}

void fx8010Free(Fx8010Program *program)
{
    if (program == NULL)
        return;
    free(program->code);
    free(program->lines);
    free(program->bank[0]);
    free(program->bank[1]);
    free(program);
}

int fx8010InputCount(const Fx8010Program *program)
{
    return program->inputCount;
}

int fx8010OutputCount(const Fx8010Program *program)
{
    return program->outputCount;
}

void fx8010SetGpr(Fx8010Program *program, uint16_t vgpr, int32_t value)
{
    program->regs[vgpr & 0xfff] = value;
}

int32_t fx8010GetGpr(const Fx8010Program *program, uint16_t vgpr)
{
    return program->regs[vgpr & 0xfff];
}

void fx8010SetGprFloat(Fx8010Program *program, uint16_t vgpr, double value)
{
    program->regs[vgpr & 0xfff] = fx8010FloatToFixed(value);
}

void fx8010SetTramAddress(Fx8010Program *program, uint16_t dataVgpr, int samples)
{
    program->regs[((dataVgpr & 0xfff) + 1) & 0xfff] = (int32_t)((uint32_t)samples << 11);
}

int fx8010SetInstruction(
    Fx8010Program *program, unsigned int number, uint8_t op, uint16_t r, uint16_t a, uint16_t x, uint16_t y)
{
    Instr instr = {.op = op};

    if (number >= program->codeCount || !supportedOp(op) || !operandIndex(a, 0, &instr.a) ||
        !operandIndex(x, 0, &instr.x) || !operandIndex(y, 0, &instr.y) || !operandIndex(r, 1, &instr.r))
        return 0;
    program->code[number] = instr;
    return 1;
}

void fx8010ClearTram(Fx8010Program *program)
{
    for (int b = 0; b < 2; b++)
        memset(program->bank[b], 0, program->bankSize[b] * sizeof(int32_t));
}

static inline int32_t sat32(int64_t v)
{
    if (v > INT32_MAX)
        return INT32_MAX;
    if (v < INT32_MIN)
        return INT32_MIN;
    return (int32_t)v;
}

/*
 * TRAM words are 16 bits wide. Guess: they hold the top 20 bits of the value as sign,
 * 3-bit exponent and 12-bit mantissa.
 */
static inline int32_t tramRoundTrip(int32_t value)
{
    uint32_t sign = value < 0 ? UINT32_MAX : 0;
    uint32_t magnitude = ((uint32_t)value & 0xfffff000u) ^ sign;
    unsigned int dropped = 12;
    if (magnitude >> 25)
        dropped = 19 - (unsigned int)__builtin_clz(magnitude);
    return (int32_t)((magnitude ^ sign) & (UINT32_MAX << dropped));
}

static inline uint32_t tramIndex(const Fx8010Program *p, int bank, int32_t address)
{
    int32_t offset = address >> 11;
    if (offset < 0)
        offset = 0;
    return (p->base[bank] + (uint32_t)offset) % p->bankSize[bank];
}

void fx8010Run(Fx8010Program *p, const int32_t *in, int32_t *out, unsigned int frames)
{
    int32_t *regs = p->regs;
    for (unsigned int f = 0; f < frames; f++)
    {
        for (int i = 0; i < p->inputCount; i++)
            regs[INPUT_BASE + i] = in[f * p->inputCount + i];

        for (unsigned int l = 0; l < p->lineCount; l++)
        {
            const TramLine *line = &p->lines[l];
            if (!line->write)
                regs[line->data] = p->bank[line->bank][tramIndex(p, line->bank, regs[line->addr])];
        }

        for (unsigned int n = 0; n < p->codeCount; n++)
        {
            const Instr *ins = &p->code[n];
            int64_t a = regs[ins->a], x = regs[ins->x], y = regs[ins->y];
            int32_t r;
            switch (ins->op)
            {
            case FX8010_MACS:
                r = sat32(a + ((x * y) >> 31));
                break;
            case FX8010_MACS1:
                r = sat32(a - ((x * y) >> 31));
                break;
            case FX8010_MACW:
                r = (int32_t)(uint32_t)(a + ((x * y) >> 31));
                break;
            case FX8010_MACW1:
                r = (int32_t)(uint32_t)(a - ((x * y) >> 31));
                break;
            case FX8010_MACINTS:
                r = sat32(a + x * y);
                break;
            case FX8010_MACINTW:
                /* wraps at 31 bits: the result is never negative */
                r = (int32_t)((uint32_t)(a + x * y) & 0x7fffffffu);
                break;
            case FX8010_ACC3:
                r = sat32(a + x + y);
                break;
            case FX8010_TSTNEG:
                r = (int32_t)(a >= y ? x : ~x);
                break;
            case FX8010_INTERP:
                r = sat32(a + ((x * (y - a)) >> 31));
                break;
            default:
                r = 0;
                break;
            }
            regs[ins->r] = r;
        }

        for (unsigned int l = 0; l < p->lineCount; l++)
        {
            const TramLine *line = &p->lines[l];
            if (line->write)
                p->bank[line->bank][tramIndex(p, line->bank, regs[line->addr])] =
                    tramRoundTrip(regs[line->data]);
        }
        for (int b = 0; b < 2; b++)
            p->base[b] = p->base[b] == 0 ? p->bankSize[b] - 1 : p->base[b] - 1;

        for (int o = 0; o < p->outputCount; o++)
            out[f * p->outputCount + o] = regs[p->outputs[o]];
    }
}
