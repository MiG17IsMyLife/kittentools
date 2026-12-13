#pragma once

#include <GL/gl.h>
#include <stdbool.h>
#include <windows.h>

extern HWND g_Window;
extern HGLRC g_GLContext;
extern HDC g_WindowDC;

void startGraphics();
void graphics_set_window_title(const char *title);
void graphics_use_window_thread(void);
bool graphics_owns_window_position(HWND window);
/* The window keeps the size the loader gave it; the guest is told the given size. */
void graphics_keep_window_size(int width, int height);
bool graphics_keeps_window_size(HWND window, int *width, int *height);
void createWindow();
void ensureGraphicsContext(void);
int makeGLCurrent(HWND win, HGLRC ctx);
struct __GLXFBConfigRec; 
int choosePixelFormatFor(HDC hdc, const struct __GLXFBConfigRec *cfg);
void processEvents();
