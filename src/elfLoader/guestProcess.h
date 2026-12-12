#pragma once

#include <stdbool.h>

void guest_process_enable_replay(void);
bool guest_process_replay_enabled(void);
bool guest_process_is_replay(void);
int guest_process_parent_pid(void);
int guest_process_fork(void);
int guest_process_waitpid(int pid, int *status, int options);
int guest_process_kill(int pid, int sig);
