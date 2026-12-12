#pragma once

#include "config/config.h"

#define WMMT4_DEFAULT_DRIVE_SERIAL "267600-000001"
#define WMMT4_DEFAULT_TERMINAL_SERIAL "267611-000001"

typedef struct {
#include "config/configDefFields.h"
#include "wmmt4Config.def"
} Wmmt4Settings;

extern Wmmt4Settings Wmmt4Config;
extern const ConfigTable Wmmt4ConfigTable;
void wmmt4_configure_display(void);
void wmmt4_log_cabinet_mode(void);
bool wmmt4_is_terminal(void);
