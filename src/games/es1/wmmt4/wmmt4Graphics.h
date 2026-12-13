#pragma once

#include <stdbool.h>
#include <windows.h>

/*
 * The game's picture, scaled over a window or monitor of another size.
 * Not supported: a window or monitor smaller than the game's resolution.
 */
void wmmt4_graphics_configure(void);

/* Where the picture is in the window's client area. */
bool wmmt4_picture_rect(RECT *rect);
