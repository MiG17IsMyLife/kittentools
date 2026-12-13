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
void graphics_keep_fullscreen_window(void);
bool graphics_keeps_fullscreen_window(HWND window);
void createWindow();
void ensureGraphicsContext(void);
int makeGLCurrent(HWND win, HGLRC ctx);
struct __GLXFBConfigRec; 
int choosePixelFormatFor(HDC hdc, const struct __GLXFBConfigRec *cfg);
void processEvents();
