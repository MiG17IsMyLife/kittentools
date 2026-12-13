#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <MinHook.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "graphics/gui.h"
#include "log/log.h"
#include "wmmt4Config.h"
#include "wmmt4Graphics.h"
#include "wmmt4Touch.h"

/* The touch panel fields read by the WMN4r 1.10.18 menu. */
typedef struct {
    uint8_t reserved[16];
    int32_t ready;
    uint8_t deviceState[60];
    int32_t x, y, pressed;
} Wmmt4Touch;

_Static_assert(offsetof(Wmmt4Touch, pressed) == 88, "WMMT4 touch field layout");

static void (*read_setting)(void *, uint8_t *, const char *);

static void read_touch_setting(void *settings, uint8_t *value, const char *name)
{
    read_setting(settings, value, name);
    /* Both cabinet modes may load the same save. Select the terminal's
     * virtual panel at runtime from its own INI. */
    if (strcmp(name, "mTouchPanel") == 0)
        *value = Wmmt4Config.touch_mouse;
}

static void update_touch(Wmmt4Touch *touch)
{
    if (!touch)
        return;
    touch->ready = 1;
    touch->pressed = 0;

    int button = Wmmt4Config.touch_button;
    if (!Wmmt4Config.touch_mouse || button < 1 || button > 255 || !g_Window ||
        GetForegroundWindow() != g_Window || !(GetAsyncKeyState(button) & 0x8000))
        return;

    POINT pointer;
    RECT rect;
    if (!GetCursorPos(&pointer) || !ScreenToClient(g_Window, &pointer) ||
        !wmmt4_picture_rect(&rect) || !PtInRect(&rect, pointer))
        return;

    touch->x = (pointer.x - rect.left) * 1360 / (rect.right - rect.left);
    touch->y = (pointer.y - rect.top) * 768 / (rect.bottom - rect.top);
    touch->pressed = 1;
}

void wmmt4_touch_install(void)
{
    static const uint8_t updateSignature[] = {0x55, 0x89, 0xe5, 0x57, 0x56, 0x53, 0x83, 0xec, 0x1c, 0x8b, 0x75, 0x08};
    static const uint8_t settingSignature[] = {0x55, 0x89, 0xe5, 0x57, 0x56, 0x53, 0x83, 0xec, 0x1c, 0x8b, 0x5d, 0x08};
    void *updateEntry = (void *)0x0837e4a0;
    void *settingEntry = (void *)0x08134ce0;
    if (memcmp(updateEntry, updateSignature, sizeof(updateSignature)) != 0 ||
        memcmp(settingEntry, settingSignature, sizeof(settingSignature)) != 0 ||
        MH_CreateHook(updateEntry, update_touch, NULL) != MH_OK)
    {
        log_error(plfBoot, "WMMT4: cannot install terminal touch panel");
        return;
    }
    if (MH_CreateHook(settingEntry, read_touch_setting, (void **)&read_setting) != MH_OK)
    {
        MH_RemoveHook(updateEntry);
        log_error(plfBoot, "WMMT4: cannot configure the terminal touch panel");
    }
}
