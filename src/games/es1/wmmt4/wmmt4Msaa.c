#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <glad/gl.h>
#include <stdlib.h>
#include <string.h>
#include "wmmt4Msaa.h"
#include "wmmt4MsaaTargets.h"
#include "../../../elfLoader/glHooks.h"
#include "../../../log/log.h"

#define MAX_SHADOWS 16
#define KNOWN_FRAMEBUFFERS 1024
#define KNOWN_TEXTURES 65536

typedef struct {
    GLuint gameFramebuffer;
    Wmmt4MsaaKind kind;
    Wmmt4MsaaTarget target;
    GLuint framebuffer;
    GLuint colors[WMMT4_MSAA_COLORS];
    GLuint depth;
    bool resolvedOnce;
} Shadow;

typedef enum { UNKNOWN, NOT_A_TARGET, IS_A_TARGET } Known;

typedef struct {
    GLuint gameDraw, gameRead;
    bool readsShadow;
    bool drawsShadow;
    /* WMN4r 1.10.18 0x89bbd2d: binding a render target whose surface has no MSAA mode (+0x30 == 0)
       disables GL_MULTISAMPLE. */
    bool gameDisabledMultisample;
    Shadow shadows[MAX_SHADOWS];
    unsigned shadowCount;
    unsigned char known[KNOWN_FRAMEBUFFERS];
    LONG seenChange;
} ThreadState;

static int g_requested;
static int g_samples = -1;
static DWORD g_tlsIndex = TLS_OUT_OF_INDEXES;
static volatile LONG g_change;
static volatile LONG g_attachedBy[KNOWN_FRAMEBUFFERS];
static volatile char g_attachedTexture[KNOWN_TEXTURES];
static volatile char g_hasShadow[KNOWN_FRAMEBUFFERS];
static volatile LONG g_drawingThread;
static volatile LONG g_otherThreadLogged;

static ThreadState *thread_state(void)
{
    ThreadState *state = TlsGetValue(g_tlsIndex);
    if (!state)
    {
        state = calloc(1, sizeof(*state));
        TlsSetValue(g_tlsIndex, state);
    }
    return state;
}

typedef struct {
    GLint read, draw;
} Bindings;

static Bindings save_bindings(void)
{
    Bindings bindings;
    glad_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bindings.read);
    glad_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bindings.draw);
    return bindings;
}

static void restore_bindings(Bindings bindings)
{
    glad_glBindFramebufferEXT(GL_READ_FRAMEBUFFER, (GLuint)bindings.read);
    glad_glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER, (GLuint)bindings.draw);
}

typedef struct {
    GLenum read, draw[WMMT4_MSAA_COLORS];
} BufferSelection;

static BufferSelection selected_buffers(void)
{
    BufferSelection selection;
    GLint value = 0;
    glad_glGetIntegerv(GL_READ_BUFFER, &value);
    selection.read = (GLenum)value;
    for (unsigned i = 0; i < WMMT4_MSAA_COLORS; i++)
    {
        glad_glGetIntegerv(GL_DRAW_BUFFER0 + i, &value);
        selection.draw[i] = (GLenum)value;
    }
    return selection;
}

static void select_buffers(const BufferSelection *selection)
{
    glad_glDrawBuffers(WMMT4_MSAA_COLORS, selection->draw);
    glad_glReadBuffer(selection->read);
}

static GLint attachment_parameter(GLenum attachment, GLenum parameter)
{
    GLint value = 0;
    glad_glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, attachment, parameter, &value);
    return value;
}

static Wmmt4MsaaSurface texture_surface(GLuint texture)
{
    GLint bound = 0, format = 0, width = 0, height = 0;
    glad_glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glad_glBindTexture(GL_TEXTURE_2D, texture);
    glad_glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    glad_glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glad_glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    glad_glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
    return (Wmmt4MsaaSurface){.texture = texture, .format = (uint32_t)format, .width = (uint32_t)width,
                              .height = (uint32_t)height};
}

static GLuint attached_texture(GLenum attachment, bool *other)
{
    GLint type = attachment_parameter(attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
    if (type == GL_NONE)
        return 0;
    if (type != GL_TEXTURE || attachment_parameter(attachment, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL) != 0 ||
        attachment_parameter(attachment, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE) != 0)
    {
        *other = true;
        return 0;
    }
    return (GLuint)attachment_parameter(attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
}

static Wmmt4MsaaTarget describe(GLuint gameFramebuffer)
{
    Wmmt4MsaaTarget target = {0};
    glad_glBindFramebufferEXT(GL_READ_FRAMEBUFFER, gameFramebuffer);
    for (unsigned i = 0; i < WMMT4_MSAA_COLORS; i++)
    {
        GLuint texture = attached_texture(GL_COLOR_ATTACHMENT0 + i, &target.hasOtherAttachment);
        if (!texture)
            break;
        target.colors[target.colorCount++] = texture_surface(texture);
    }
    GLuint depth = attached_texture(GL_DEPTH_ATTACHMENT, &target.hasOtherAttachment);
    if (depth)
        target.depth = texture_surface(depth);
    GLuint stencil = attached_texture(GL_STENCIL_ATTACHMENT, &target.hasOtherAttachment);
    if (stencil && stencil != depth)
        target.hasOtherAttachment = true;
    return target;
}

static Shadow *shadow_of(ThreadState *state, GLuint gameFramebuffer)
{
    if (!gameFramebuffer)
        return NULL;
    for (unsigned i = 0; i < state->shadowCount; i++)
        if (state->shadows[i].gameFramebuffer == gameFramebuffer)
            return &state->shadows[i];
    return NULL;
}

static Shadow *multiple_with_depth(ThreadState *state, GLuint depthTexture)
{
    for (unsigned i = 0; i < state->shadowCount; i++)
        if (state->shadows[i].kind == WMMT4_MSAA_MULTIPLE && state->shadows[i].target.depth.texture == depthTexture)
            return &state->shadows[i];
    return NULL;
}

static GLuint multisampled_renderbuffer(const Wmmt4MsaaSurface *surface)
{
    GLuint renderbuffer;
    glad_glGenRenderbuffers(1, &renderbuffer);
    glad_glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glad_glRenderbufferStorageMultisample(GL_RENDERBUFFER, g_samples, surface->format, (GLsizei)surface->width,
                                          (GLsizei)surface->height);
    return renderbuffer;
}

static void delete_shadow(Shadow *shadow)
{
    glad_glDeleteFramebuffers(1, &shadow->framebuffer);
    glad_glDeleteRenderbuffers((GLsizei)shadow->target.colorCount, shadow->colors);
    if (shadow->kind == WMMT4_MSAA_MULTIPLE)
        glad_glDeleteRenderbuffers(1, &shadow->depth);
}

static bool make_shadow(Shadow *shadow, GLuint sharedDepth)
{
    GLint renderbuffer = 0;
    glad_glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);

    glad_glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER, shadow->gameFramebuffer);
    BufferSelection gameSelection = selected_buffers();

    glad_glGenFramebuffers(1, &shadow->framebuffer);
    glad_glBindFramebufferEXT(GL_FRAMEBUFFER, shadow->framebuffer);
    for (unsigned i = 0; i < shadow->target.colorCount; i++)
    {
        shadow->colors[i] = multisampled_renderbuffer(&shadow->target.colors[i]);
        glad_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, shadow->colors[i]);
    }
    shadow->depth = sharedDepth ? sharedDepth : multisampled_renderbuffer(&shadow->target.depth);
    glad_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, shadow->depth);
    if (wmmt4_msaa_format_has_stencil(shadow->target.depth.format))
        glad_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, shadow->depth);
    select_buffers(&gameSelection);

    GLenum status = glad_glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glad_glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)renderbuffer);
    if (status == GL_FRAMEBUFFER_COMPLETE)
        return true;

    log_error(plfGUI, "WMMT4: the %dx multisampled framebuffer for framebuffer %u is not complete (0x%x); "
                      "it is drawn without multisampling",
              g_samples, shadow->gameFramebuffer, status);
    delete_shadow(shadow);
    return false;
}

static void resolve(Shadow *shadow)
{
    Bindings bindings = save_bindings();
    GLboolean scissor = glad_glIsEnabled(GL_SCISSOR_TEST);
    glad_glDisable(GL_SCISSOR_TEST);

    glad_glBindFramebufferEXT(GL_READ_FRAMEBUFFER, shadow->framebuffer);
    glad_glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER, shadow->gameFramebuffer);
    BufferSelection selection = selected_buffers();

    GLint width = (GLint)shadow->target.depth.width, height = (GLint)shadow->target.depth.height;
    for (unsigned i = 0; i < shadow->target.colorCount; i++)
    {
        glad_glReadBuffer(GL_COLOR_ATTACHMENT0 + i);
        glad_glDrawBuffer(GL_COLOR_ATTACHMENT0 + i);
        glad_glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    /* Unknown whether the game reads the depth texture of these framebuffers. */
    GLbitfield depth = GL_DEPTH_BUFFER_BIT;
    if (wmmt4_msaa_format_has_stencil(shadow->target.depth.format))
        depth |= GL_STENCIL_BUFFER_BIT;
    glad_glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, depth, GL_NEAREST);
    select_buffers(&selection);

    if (!shadow->resolvedOnce)
    {
        shadow->resolvedOnce = true;
        GLenum error = glad_glGetError();
        if (error != GL_NO_ERROR)
            log_error(plfGUI, "WMMT4: resolving the multisampled framebuffer of framebuffer %u gave GL error 0x%x",
                      shadow->gameFramebuffer, error);
    }

    if (scissor)
        glad_glEnable(GL_SCISSOR_TEST);
    restore_bindings(bindings);
}

static void forget_shadow(ThreadState *state, Shadow *shadow)
{
    g_hasShadow[shadow->gameFramebuffer] = 0;
    delete_shadow(shadow);
    *shadow = state->shadows[--state->shadowCount];
}

static void drop_stale_shadows(ThreadState *state)
{
    Bindings bindings = save_bindings();
    for (unsigned i = state->shadowCount; i-- > 0;)
    {
        Shadow *shadow = &state->shadows[i];
        bool stale = !glad_glIsFramebuffer(shadow->gameFramebuffer);
        if (!stale)
        {
            Wmmt4MsaaTarget now = describe(shadow->gameFramebuffer);
            stale = !wmmt4_msaa_same_target(&now, &shadow->target);
        }
        if (stale)
        {
            log_info(plfGUI, "WMMT4: framebuffer %u changed or was deleted; its multisampled framebuffer is dropped",
                     shadow->gameFramebuffer);
            forget_shadow(state, shadow);
        }
    }
    for (unsigned i = state->shadowCount; i-- > 0;)
    {
        Shadow *shadow = &state->shadows[i];
        if (shadow->kind != WMMT4_MSAA_ALIAS)
            continue;
        Shadow *owner = multiple_with_depth(state, shadow->target.depth.texture);
        if (!owner || owner->depth != shadow->depth)
            forget_shadow(state, shadow);
    }
    memset(state->known, UNKNOWN, sizeof(state->known));
    restore_bindings(bindings);
}

static bool is_drawing_thread(void)
{
    LONG thread = (LONG)GetCurrentThreadId();
    LONG owner = InterlockedCompareExchange(&g_drawingThread, thread, 0);
    if (owner == 0 || owner == thread)
        return true;
    if (!InterlockedExchange(&g_otherThreadLogged, 1))
        log_warn(plfGUI, "WMMT4: thread %ld also draws into a multisampled framebuffer of thread %ld; "
                         "what it draws there is not multisampled",
                 thread, owner);
    return false;
}

static bool have_samples(void)
{
    if (g_samples >= 0)
        return g_samples > 0;
    GLint limit = 0;
    glad_glGetIntegerv(GL_MAX_SAMPLES, &limit);
    g_samples = wmmt4_msaa_sample_count(g_requested, limit);
    if (g_samples != g_requested)
        log_warn(plfGUI, "WMMT4: the driver allows %d samples; msaa_samples = %d becomes %d", limit, g_requested, g_samples);
    return g_samples > 0;
}

static Shadow *shadow_for_drawing(ThreadState *state, GLuint gameFramebuffer)
{
    Shadow *shadow = shadow_of(state, gameFramebuffer);
    if (shadow || !gameFramebuffer || gameFramebuffer >= KNOWN_FRAMEBUFFERS)
        return shadow;
    if (state->known[gameFramebuffer] == NOT_A_TARGET)
        return NULL;
    if (g_attachedBy[gameFramebuffer] == (LONG)GetCurrentThreadId() || !have_samples())
        return NULL;

    Bindings bindings = save_bindings();
    Wmmt4MsaaTarget target = describe(gameFramebuffer);
    Shadow *depthOwner = target.depth.texture ? multiple_with_depth(state, target.depth.texture) : NULL;
    Wmmt4MsaaKind kind = wmmt4_msaa_classify(&target, depthOwner != NULL);
    state->known[gameFramebuffer] = NOT_A_TARGET;
    if (kind != WMMT4_MSAA_NONE && state->shadowCount < MAX_SHADOWS && is_drawing_thread())
    {
        shadow = &state->shadows[state->shadowCount];
        *shadow = (Shadow){.gameFramebuffer = gameFramebuffer, .kind = kind, .target = target};
        if (make_shadow(shadow, kind == WMMT4_MSAA_ALIAS ? depthOwner->depth : 0))
        {
            state->shadowCount++;
            state->known[gameFramebuffer] = IS_A_TARGET;
            g_hasShadow[gameFramebuffer] = 1;
            log_info(plfGUI, "WMMT4: framebuffer %u (%u colors, %ux%u%s) is drawn with %d samples", gameFramebuffer,
                     target.colorCount, target.depth.width, target.depth.height,
                     kind == WMMT4_MSAA_ALIAS ? ", shares its depth" : "", g_samples);
            if (kind == WMMT4_MSAA_MULTIPLE)
                for (unsigned i = 0; i < KNOWN_FRAMEBUFFERS; i++)
                    if (state->known[i] == NOT_A_TARGET)
                        state->known[i] = UNKNOWN;
        }
        else
            shadow = NULL;
    }
    restore_bindings(bindings);
    return shadow;
}

static void set_draws_shadow(ThreadState *state, bool drawsShadow)
{
    if (state->drawsShadow == drawsShadow)
        return;
    state->drawsShadow = drawsShadow;
    if (drawsShadow || !state->gameDisabledMultisample)
        glad_glEnable(GL_MULTISAMPLE);
    else
        glad_glDisable(GL_MULTISAMPLE);
}

static GLuint on_bind(GLenum target, GLuint framebuffer)
{
    ThreadState *state = thread_state();
    if (!state)
        return framebuffer;
    bool draws = target != GL_READ_FRAMEBUFFER, reads = target != GL_DRAW_FRAMEBUFFER;

    LONG change = g_change;
    if (change != state->seenChange)
    {
        state->seenChange = change;
        drop_stale_shadows(state);
    }
    if (reads)
    {
        state->gameRead = framebuffer;
        state->readsShadow = false;
    }
    if (!draws)
        return framebuffer;

    Shadow *left = state->gameDraw != framebuffer ? shadow_of(state, state->gameDraw) : NULL;
    if (left)
        resolve(left);
    state->gameDraw = framebuffer;
    Shadow *shadow = shadow_for_drawing(state, framebuffer);
    set_draws_shadow(state, shadow != NULL);
    if (!shadow)
        return framebuffer;
    state->readsShadow = reads;
    return shadow->framebuffer;
}

static bool on_capability(GLenum capability, bool enable)
{
    if (capability != GL_MULTISAMPLE)
        return enable;
    ThreadState *state = thread_state();
    if (!state)
        return enable;
    state->gameDisabledMultisample = !enable;
    return enable || state->drawsShadow;
}

static void before_read(void)
{
    ThreadState *state = thread_state();
    if (!state || !state->readsShadow)
        return;
    Shadow *shadow = shadow_of(state, state->gameRead);
    if (!shadow)
        return;
    resolve(shadow);
    glad_glBindFramebufferEXT(GL_READ_FRAMEBUFFER, shadow->gameFramebuffer);
    state->readsShadow = false;
}

static void on_attach(GLenum textureTarget, GLuint texture)
{
    ThreadState *state = thread_state();
    GLuint framebuffer = state ? state->gameDraw : KNOWN_FRAMEBUFFERS;
    if (texture < KNOWN_TEXTURES)
        g_attachedTexture[texture] = 1;
    /* WMN4r 1.10.18 0x89bbd5f: a cube map target attaches its face each time it is bound. */
    bool cubeMapFace = textureTarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textureTarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (framebuffer < KNOWN_FRAMEBUFFERS)
    {
        if (cubeMapFace && !g_hasShadow[framebuffer])
            return;
        InterlockedExchange(&g_attachedBy[framebuffer], (LONG)GetCurrentThreadId());
    }
    InterlockedIncrement(&g_change);
}

/* WMN4r 1.10.18 0x89bba2c: the mipmaps of a render target are made while it is still bound. */
static void before_generate_mipmap(void)
{
    ThreadState *state = thread_state();
    if (!state || !state->drawsShadow)
        return;
    Shadow *shadow = shadow_of(state, state->gameDraw);
    if (shadow)
        resolve(shadow);
}

static void on_delete_framebuffers(void)
{
    InterlockedIncrement(&g_change);
}

static void on_delete_textures(GLsizei count, const GLuint *textures)
{
    for (GLsizei i = 0; i < count; i++)
    {
        bool wasAttached = textures[i] >= KNOWN_TEXTURES || g_attachedTexture[textures[i]];
        if (!wasAttached)
            continue;
        if (textures[i] < KNOWN_TEXTURES)
            g_attachedTexture[textures[i]] = 0;
        InterlockedIncrement(&g_change);
    }
}

void wmmt4_msaa_configure(int samples)
{
    if (wmmt4_msaa_sample_count(samples, samples) < 0)
    {
        log_error(plfGUI, "WMMT4: msaa_samples = %d is not supported (0, 2, 4 or 8); multisampling is off", samples);
        return;
    }
    if (samples == 0)
        return;
    g_tlsIndex = TlsAlloc();
    if (g_tlsIndex == TLS_OUT_OF_INDEXES)
    {
        log_error(plfGUI, "WMMT4: no thread slot left; multisampling is off");
        return;
    }
    g_requested = samples;
    static const GLHooksFramebufferObserver observer = {
        .bind = on_bind,
        .attached = on_attach,
        .deletedFramebuffers = on_delete_framebuffers,
        .deletedTextures = on_delete_textures,
        .beforeRead = before_read,
        .beforeGenerateMipmap = before_generate_mipmap,
        .capability = on_capability,
    };
    GLHooks_SetFramebufferObserver(&observer);
    log_info(plfGUI, "WMMT4: the scene is drawn with %d samples", samples);
}
