#include "../../elfLoader/glHooks.h"
#include "idasFullscreen.h"
#include "../../config/config.h"
#include "../../graphics/gui.h"
#include "../../hooks/glx.h"
#include "../../log/log.h"

static GLuint g_sceneFbo, g_sceneColor, g_sceneDepth;
static bool g_sceneTried;

static GLint g_savedDraw, g_savedRead;
static GLboolean g_savedScissor, g_savedMask[4];
static GLfloat g_savedClear[4];

static void create_scene_target(void)
{
    g_sceneTried = true;

    int width = Config.display.width, height = Config.display.height;
    RECT client;
    GetClientRect(g_Window, &client);
    if (client.right == width && client.bottom == height)
    {
        log_info(plfGUI, "Fullscreen: %dx%d is the monitor's size, no scaling", width, height);
        return;
    }

    GLint renderbuffer = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
    glGenRenderbuffers(1, &g_sceneColor);
    glBindRenderbuffer(GL_RENDERBUFFER, g_sceneColor);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
    glGenRenderbuffers(1, &g_sceneDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_sceneDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)renderbuffer);

    GLint draw = 0, read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGenFramebuffers(1, &g_sceneFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_sceneFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_sceneColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_sceneDepth);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        log_error(plfGUI, "Fullscreen: the %dx%d render target is incomplete (0x%04x); the picture is not scaled",
                  width, height, status);
        glDeleteFramebuffers(1, &g_sceneFbo);
        glDeleteRenderbuffers(1, &g_sceneColor);
        glDeleteRenderbuffers(1, &g_sceneDepth);
        g_sceneFbo = 0;
        return;
    }
    log_info(plfGUI, "Fullscreen: %dx%d scaled to fit %ldx%ld", width, height, client.right, client.bottom);
}

static void replace_binding(GLenum target, GLenum query, GLuint from, GLuint to)
{
    GLint bound = 0;
    glGetIntegerv(query, &bound);
    if ((GLuint)bound == from)
        glBindFramebuffer(target, to);
}

/* The game uses one context for its window and its pbuffers, and the framebuffer binding belongs to the
 * context: only the window is replaced. */
static void on_make_current(bool window)
{
    if (window && !g_sceneTried)
        create_scene_target();
    if (!g_sceneFbo)
        return;

    GLuint from = window ? 0 : g_sceneFbo;
    GLuint to = window ? g_sceneFbo : 0;
    replace_binding(GL_DRAW_FRAMEBUFFER, GL_DRAW_FRAMEBUFFER_BINDING, from, to);
    replace_binding(GL_READ_FRAMEBUFFER, GL_READ_FRAMEBUFFER_BINDING, from, to);
    GLHooks_SetDefaultFramebuffer(to);
}

static void before_swap(void)
{
    if (!g_sceneTried)
        on_make_current(true);
    if (!g_sceneFbo)
        return;

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &g_savedDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &g_savedRead);
    g_savedScissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetBooleanv(GL_COLOR_WRITEMASK, g_savedMask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, g_savedClear);

    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_sceneFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    RECT client;
    GetClientRect(g_Window, &client);
    int width = client.right, height = client.bottom;
    int gameWidth = Config.display.width, gameHeight = Config.display.height;
    if (width > 0 && height > 0)
    {
        int w = width, h = height;
        if ((long long)width * gameHeight > (long long)height * gameWidth)
            w = (int)((long long)height * gameWidth / gameHeight);
        else
            h = (int)((long long)width * gameHeight / gameWidth);
        int x = (width - w) / 2, y = (height - h) / 2;
        glBlitFramebuffer(0, 0, gameWidth, gameHeight, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
}

static void after_swap(void)
{
    if (!g_sceneFbo)
        return;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)g_savedDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)g_savedRead);
    if (g_savedScissor)
        glEnable(GL_SCISSOR_TEST);
    glColorMask(g_savedMask[0], g_savedMask[1], g_savedMask[2], g_savedMask[3]);
    glClearColor(g_savedClear[0], g_savedClear[1], g_savedClear[2], g_savedClear[3]);
}

void installIDASFullscreen(void)
{
    static const GlxPresentHooks hooks = {
        .makeCurrent = on_make_current,
        .beforeSwap = before_swap,
        .afterSwap = after_swap,
    };
    if (Config.display.fullscreen)
        glx_setPresentHooks(&hooks);
}
