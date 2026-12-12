#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "elfTls.h"
#include "symbol.h"
#include "../log/log.h"

typedef struct
{
    const void *initialData;
    size_t initialSize;
    size_t size;
    size_t alignment;
    DWORD slot;
} GuestTlsModule;

typedef struct
{
    uint32_t module;
    uint32_t offset;
} GuestTlsIndex;

static GuestTlsModule modules[65];
static size_t moduleCount;
static uint32_t executableModule;
static uintptr_t executableStart;
static size_t executableSize;
static size_t executableTlsSpan;

static void CALLBACK free_tls_block(void *block)
{
    _aligned_free(block);
}

bool elf_tls_register(ElfLoader *loader)
{
    const ElfFile *elf = &loader->elf;
    for (size_t i = 0; i < get_segment_count(elf); ++i)
    {
        const Elf32_Phdr *segment = get_segment(elf, i);
        if (segment->p_type != PT_TLS || segment->p_memsz == 0)
            continue;

        size_t alignment = segment->p_align;
        bool mapped = false;
        for (size_t j = 0; j < get_segment_count(elf); ++j)
        {
            const Elf32_Phdr *loadSegment = get_segment(elf, j);
            if (loadSegment->p_type == PT_LOAD && segment->p_vaddr >= loadSegment->p_vaddr &&
                (uint64_t)segment->p_vaddr + segment->p_filesz <=
                (uint64_t)loadSegment->p_vaddr + loadSegment->p_memsz)
            {
                mapped = true;
                break;
            }
        }

        if (!mapped || segment->p_filesz > segment->p_memsz ||
            (alignment && (alignment & (alignment - 1))) ||
            moduleCount == sizeof(modules) / sizeof(modules[0]))
        {
            log_error(plfELFLoader, "Invalid or unsupported TLS segment in %s", loader->path);
            return false;
        }

        DWORD slot = FlsAlloc(free_tls_block);
        if (slot == FLS_OUT_OF_INDEXES)
        {
            log_error(plfELFLoader, "Failed to allocate a TLS slot for %s", loader->path);
            return false;
        }
        modules[moduleCount] = (GuestTlsModule){
            .initialData = (const void *)(uintptr_t)(segment->p_vaddr + loader->loadBias),
            .initialSize = segment->p_filesz,
            .size = segment->p_memsz,
            .alignment = alignment > sizeof(void *) ? alignment : sizeof(void *),
            .slot = slot,
        };
        loader->tlsModule = ++moduleCount;
        if (get_type(elf) == ET_EXEC && alignment && segment->p_vaddr % alignment == 0)
        {
            for (size_t j = 0; j < get_segment_count(elf); ++j)
            {
                const Elf32_Phdr *code = get_segment(elf, j);
                if (code->p_type == PT_LOAD && (code->p_flags & PF_X))
                {
                    executableModule = loader->tlsModule;
                    executableStart = (uintptr_t)code->p_vaddr + loader->loadBias;
                    executableSize = code->p_memsz;
                    executableTlsSpan = (segment->p_memsz + alignment - 1) & ~(alignment - 1);
                    break;
                }
            }
        }
        break;
    }
    return true;
}

static void *guest_tls_address(const GuestTlsIndex *index)
{
    if (!index || index->module == 0 || index->module > moduleCount)
        return NULL;

    const GuestTlsModule *module = &modules[index->module - 1];
    if (index->offset >= module->size)
        return NULL;

    unsigned char *block = FlsGetValue(module->slot);
    if (!block)
    {
        block = _aligned_malloc(module->size, module->alignment);
        if (!block || !FlsSetValue(module->slot, block))
        {
            _aligned_free(block);
            log_fatal(plfELFLoader, "Failed to allocate a guest thread-local storage block");
            abort();
        }
        memcpy(block, module->initialData, module->initialSize);
        memset(block + module->initialSize, 0, module->size - module->initialSize);
    }
    return block + index->offset;
}

static bool decode_tls_address(const uint8_t *code, size_t available, DWORD *const registers[8],
                               uint32_t *address, size_t *length)
{
    if (!available)
        return false;
    unsigned int mode = code[0] >> 6;
    unsigned int base = code[0] & 7;
    if (mode == 3)
        return false;

    uint32_t offset = 0;
    size_t used = 1;
    if (base == 4) {
        if (available < 2)
            return false;
        uint8_t sib = code[used++];
        unsigned int index = (sib >> 3) & 7;
        if (index != 4)
            offset = *registers[index] << (sib >> 6);
        base = sib & 7;
    }
    bool hasBase = mode != 0 || base != 5;
    if (hasBase)
        offset += *registers[base];
    if (mode == 1) {
        if (available - used < 1)
            return false;
        offset += (int8_t)code[used++];
    } else if (mode == 2 || !hasBase) {
        uint32_t displacement;
        if (available - used < sizeof(displacement))
            return false;
        memcpy(&displacement, code + used, sizeof(displacement));
        offset += displacement;
        used += sizeof(displacement);
    }
    *address = offset;
    *length = used;
    return true;
}

bool elf_tls_handle_local_exec(CONTEXT *context)
{
    uintptr_t ip = context->Eip;
    if (!executableModule || ip < executableStart || ip - executableStart >= executableSize)
        return false;

    /* A linked i386 executable can use GS-relative operands for its static TLS.
     * Resolve the memory operand in the thread's ELF TLS block. */
    const uint8_t *code = (const uint8_t *)ip;
    size_t available = executableSize - (ip - executableStart);
    if (available < 3 || code[0] != 0x65)
        return false;

    enum { MOV_FROM_TLS = 0x8b, MOV_TO_TLS = 0x89, SUB_FROM_TLS = 0x2b, SBB_FROM_TLS = 0x1b };
    uint8_t opcode = code[1];
    unsigned int reg = 0;
    uint32_t address;
    size_t operandSize;
    DWORD *registers[] = {&context->Eax, &context->Ecx, &context->Edx, &context->Ebx,
                          &context->Esp, &context->Ebp, &context->Esi, &context->Edi};
    if (opcode == 0xa1 || opcode == 0xa3)
    {
        operandSize = sizeof(address);
        if (available - 2 < operandSize)
            return false;
        opcode = opcode == 0xa1 ? MOV_FROM_TLS : MOV_TO_TLS;
        memcpy(&address, code + 2, operandSize);
    }
    else if (opcode == MOV_FROM_TLS || opcode == MOV_TO_TLS || opcode == SUB_FROM_TLS || opcode == SBB_FROM_TLS)
    {
        if (!decode_tls_address(code + 2, available - 2, registers, &address, &operandSize))
            return false;
        reg = (code[2] >> 3) & 7;
    }
    else
        return false;

    const GuestTlsModule *module = &modules[executableModule - 1];
    int32_t displacement = (int32_t)address;
    int64_t offset = (int64_t)executableTlsSpan + displacement;
    if (displacement >= 0 || offset < 0 || offset + (int64_t)sizeof(DWORD) > module->size)
        return false;

    DWORD savedError = GetLastError();
    GuestTlsIndex index = {executableModule, (uint32_t)offset};
    void *field = guest_tls_address(&index);
    if (opcode == MOV_TO_TLS)
        memcpy(field, registers[reg], sizeof(DWORD));
    else if (opcode == MOV_FROM_TLS)
        memcpy(registers[reg], field, sizeof(DWORD));
    else
    {
        const DWORD carryFlag = 1u << 0;
        const DWORD arithmeticFlags = carryFlag | (1u << 2) | (1u << 4) |
                                      (1u << 6) | (1u << 7) | (1u << 11);
        DWORD borrow = opcode == SBB_FROM_TLS ? context->EFlags & carryFlag : 0;
        DWORD result = *registers[reg];
        DWORD operand, flags;
        memcpy(&operand, field, sizeof(operand));
        /* SBB with no input borrow is SUB. Copy back only the flags both instructions set. */
        __asm__ volatile("btl $0, %[borrow]\n\t"
                         "sbbl %[operand], %[result]\n\t"
                         "pushfl\n\t"
                         "popl %[flags]"
                         : [result] "+r"(result), [flags] "=r"(flags)
                         : [borrow] "r"(borrow), [operand] "r"(operand)
                         : "cc");
        *registers[reg] = result;
        context->EFlags = (context->EFlags & ~arithmeticFlags) | (flags & arithmeticFlags);
    }
    context->Eip += 2 + operandSize;
    SetLastError(savedError);
    return true;
}

/* i386 GNU libraries pass the descriptor in EAX to the three-underscore entry point. */
static void *__attribute__((regparm(1))) guest_tls_address_regparm(const GuestTlsIndex *index)
{
    return guest_tls_address(index);
}

void elf_tls_init_bridges(void)
{
    symbol_register("__tls_get_addr", guest_tls_address, NULL);
    symbol_register("___tls_get_addr", guest_tls_address_regparm, NULL);
}
