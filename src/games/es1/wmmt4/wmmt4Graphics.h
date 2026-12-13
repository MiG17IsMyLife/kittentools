#pragma once

#include <stdbool.h>
#include <windows.h>

/*
 * Fullscreen picture.
 *
 * The cabinet's X screen has the game's resolution and its monitor scales
 * that signal. Here the fullscreen window has the monitor's resolution, the
 * game is told its own resolution and draws that much of the back buffer,
 * and the picture is scaled over the window just before the swap.
 *
 * Not supported: a monitor smaller than the game's resolution. The game then
 * runs in a window.
 */
void wmmt4_graphics_configure(void);

/* Where the picture is in the window's client area. */
bool wmmt4_picture_rect(RECT *rect);
