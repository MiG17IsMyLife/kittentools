#include <glad/gl.h>
#include <windows.h>
#include <stdbool.h>

#include "config/config.h"
#include "graphics/gui.h"
#include "hooks/glx.h"
#include "log/log.h"
#include "wmmt4Config.h"
#include "wmmt4Graphics.h"

static bool g_scaled;
static int g_gameWidth, g_gameHeight;

/* A framebuffer object belongs to the context that made it; the game swaps in one context
   (WMN4r 1.10.18: not the one that binds framebuffer 0). */
static HGLRC g_copyContext;
static GLuint g_copyFbo, g_copyColor;

static bool client_size(int *width, int *height)
{
    RECT client;
    if (!g_Window || !GetClientRect(g_Window, &client))
        return false;
    *width = client.right;
    *height = client.bottom;
    return *width > 0 && *height > 0;
}

static void picture_in(int width, int height, int *x, int *y, int *w, int *h)
{
    *x = 0;
    *y = 0;
    *w = width;
    *h = height;
    if (Wmmt4Config.stretch)
        return;
    if ((long long)width * g_gameHeight > (long long)height * g_gameWidth)
        *w = (int)((long long)height * g_gameWidth / g_gameHeight);
    else
        *h = (int)((long long)width * g_gameHeight / g_gameWidth);
    *x = (width - *w) / 2;
    *y = (height - *h) / 2;
}

bool wmmt4_picture_rect(RECT *rect)
{
    int width, height;
    if (!client_size(&width, &height))
        return false;
    if (!g_scaled)
    {
        SetRect(rect, 0, 0, width, height);
        return true;
    }
    int x, y, w, h;
    picture_in(width, height, &x, &y, &w, &h);
    SetRect(rect, x, y, x + w, y + h);
    return true;
}

static bool copy_target(HGLRC context)
{
    if (context == g_copyContext)
        return g_copyFbo != 0;
    if (g_copyContext)
        log_warn(plfGUI, "WMMT4: the swap moved to another GL context; the fullscreen copy is made again");
    g_copyContext = context;
    g_copyFbo = 0;

    GLint renderbuffer = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
    if (g_copyColor)
        glDeleteRenderbuffers(1, &g_copyColor);
    glGenRenderbuffers(1, &g_copyColor);
    glBindRenderbuffer(GL_RENDERBUFFER, g_copyColor);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, g_gameWidth, g_gameHeight);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)renderbuffer);

    glGenFramebuffers(1, &g_copyFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_copyFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_copyColor);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        log_error(plfGUI, "WMMT4: the %dx%d fullscreen copy is incomplete (0x%04x); the picture is not scaled",
                  g_gameWidth, g_gameHeight, status);
        glDeleteFramebuffers(1, &g_copyFbo);
        g_copyFbo = 0;
        return false;
    }
    return true;
}

typedef struct {
    GLint draw, read, drawBuffer, readBuffer;
    GLboolean scissor, mask[4];
    GLfloat clear[4];
} SavedState;

static void use_back_buffer(SavedState *saved)
{
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved->draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved->read);
    saved->scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetBooleanv(GL_COLOR_WRITEMASK, saved->mask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, saved->clear);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGetIntegerv(GL_DRAW_BUFFER, &saved->drawBuffer);
    glGetIntegerv(GL_READ_BUFFER, &saved->readBuffer);
    glDrawBuffer(GL_BACK);
    glReadBuffer(GL_BACK);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

static void restore_state(const SavedState *saved)
{
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDrawBuffer((GLenum)saved->drawBuffer);
    glReadBuffer((GLenum)saved->readBuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)saved->draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)saved->read);
    if (saved->scissor)
        glEnable(GL_SCISSOR_TEST);
    glColorMask(saved->mask[0], saved->mask[1], saved->mask[2], saved->mask[3]);
    glClearColor(saved->clear[0], saved->clear[1], saved->clear[2], saved->clear[3]);
}

static bool g_copied;

static void scale_picture(void)
{
    g_copied = false;
    HGLRC context = wglGetCurrentContext();
    int width, height;
    if (!context || !client_size(&width, &height))
        return;

    SavedState saved;
    use_back_buffer(&saved);
    if (copy_target(context))
    {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copyFbo);
        glBlitFramebuffer(0, 0, g_gameWidth, g_gameHeight, 0, 0, g_gameWidth, g_gameHeight, GL_COLOR_BUFFER_BIT,
                          GL_NEAREST);

        int x, y, w, h;
        picture_in(width, height, &x, &y, &w, &h);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g_copyFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        /* Window rows count from the top, framebuffer rows from the bottom. */
        glBlitFramebuffer(0, 0, g_gameWidth, g_gameHeight, x, height - y - h, x + w, height - y, GL_COLOR_BUFFER_BIT,
                          GL_LINEAR);
        g_copied = true;
    }
    restore_state(&saved);
}

/* A swap without a new drawing would scale the scaled picture again, so the back buffer gets the
   game's own picture back. That WMN4r 1.10.18 swaps so is a guess (推測) from a picture seen enlarged
   from its lower left corner for a moment. */
static void put_picture_back(void)
{
    if (!g_copied || wglGetCurrentContext() != g_copyContext)
        return;
    SavedState saved;
    use_back_buffer(&saved);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_copyFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, g_gameWidth, g_gameHeight, 0, 0, g_gameWidth, g_gameHeight, GL_COLOR_BUFFER_BIT,
                      GL_NEAREST);
    restore_state(&saved);
}

void wmmt4_graphics_configure(void)
{
    if (!Config.display.fullscreen)
        return;
    g_gameWidth = Config.display.width;
    g_gameHeight = Config.display.height;

    DEVMODE mode = {.dmSize = sizeof(mode)};
    if (!EnumDisplaySettings(NULL, ENUM_CURRENT_SETTINGS, &mode))
    {
        log_error(plfGUI, "WMMT4: cannot read the monitor's resolution; fullscreen is off");
        Config.display.fullscreen = false;
        return;
    }
    if ((int)mode.dmPelsWidth < g_gameWidth || (int)mode.dmPelsHeight < g_gameHeight)
    {
        log_error(plfGUI, "WMMT4: fullscreen is not supported on a %lux%lu monitor, which is smaller than the "
                  "game's %dx%d; fullscreen is off", mode.dmPelsWidth, mode.dmPelsHeight, g_gameWidth, g_gameHeight);
        Config.display.fullscreen = false;
        return;
    }

    g_scaled = true;
    graphics_keep_fullscreen_window();
    glx_set_swap_callbacks(scale_picture, put_picture_back);
    log_info(plfGUI, "WMMT4: fullscreen shows the game's %dx%d picture on %lux%lu%s", g_gameWidth, g_gameHeight,
             mode.dmPelsWidth, mode.dmPelsHeight, Wmmt4Config.stretch ? " (stretched)" : " (black bars)");
}
