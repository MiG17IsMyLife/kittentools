#include <stddef.h>
#include <string.h>

#include "wmmt4Config.h"
#include "wmmt4Graphics.h"
#include "graphics/internalRes.h"
#include "graphics/msaa.h"
#include "graphics/textureFilter.h"
#include "log/log.h"

Wmmt4Settings Wmmt4Config = {
#include "config/configDefDefaults.h"
#include "wmmt4Config.def"
};

static const ConfigItem items[] = {
#define CONFIG_DEF_OFFSET(s, n) offsetof(Wmmt4Settings, n)
#include "config/configDefItems.h"
#include "wmmt4Config.def"
#undef CONFIG_DEF_OFFSET
};

const ConfigTable Wmmt4ConfigTable = {
    .items = items,
    .count = sizeof(items) / sizeof(items[0]),
    .values = &Wmmt4Config,
};

bool wmmt4_is_terminal(void)
{
    return _stricmp(Wmmt4Config.cabinet_mode, "terminal") == 0;
}

void wmmt4_log_cabinet_mode(void)
{
    bool terminal = wmmt4_is_terminal();
    if (!terminal && _stricmp(Wmmt4Config.cabinet_mode, "drive") != 0)
        log_warn(plfBoot, "WMMT4: unknown cabinet mode '%s'; using drive", Wmmt4Config.cabinet_mode);
    log_info(plfBoot, "WMMT4: cabinet mode %s", terminal ? "terminal" : "drive");
}

void wmmt4_configure_display(void)
{
    Config.display.fullscreen = Wmmt4Config.fullscreen;
    Config.display.borderless = Wmmt4Config.borderless;
    Config.display.dipsw = Wmmt4Config.cabinet_resolution;
    Config.sysconf.dipsw = Wmmt4Config.dip_switches;
    Config.display.width = Wmmt4Config.window_width;
    Config.display.height = Wmmt4Config.window_height;
    Config.display.render_scale = Wmmt4Config.render_scale;
    Config.display.msaa_samples = Wmmt4Config.msaa_samples;
    Config.display.anisotropic = Wmmt4Config.anisotropic;
    config_apply_display_resolution();
    wmmt4_graphics_configure();

    irInit();
    msInit();
    tfInit();
}
