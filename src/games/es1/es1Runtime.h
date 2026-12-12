#pragma once

#include <stddef.h>

void es1_prepare_runtime(void);
void es1_prepare_storage(const char *const directories[], size_t count);

/* For titles whose first fork starts the Arcade Linux monitor. */
void es1_enable_monitor(int (*handle_command)(const char *command));
