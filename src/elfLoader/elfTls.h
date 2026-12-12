#pragma once

#include "elfLoader.h"

struct _CONTEXT;

bool elf_tls_register(ElfLoader *loader);
void elf_tls_init_bridges(void);
bool elf_tls_handle_local_exec(struct _CONTEXT *context);
