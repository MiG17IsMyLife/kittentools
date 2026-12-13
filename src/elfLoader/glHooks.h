#pragma once
#include <glad/gl.h>

void *GLHooks_GetProcAddress(const char *procName);
void GLHooks_UseLegacyClampToEdge(void);
void GLHooks_EnableSharedFramebufferUpdates(void);

/* Stand-in for the default framebuffer; 0 = off. */
void GLHooks_SetDefaultFramebuffer(GLuint fbo);

typedef GLuint (*GLHooksReadResolver)(void);
void GLHooks_SetDefaultReadResolver(GLHooksReadResolver resolver);

/* For a game that binds framebuffer objects of its own in place of the guest's. Every member must be set. */
typedef struct GLHooksFramebufferObserver
{
    /* Returns the framebuffer object to bind. */
    GLuint (*bind)(GLenum target, GLuint framebuffer);
    /* 0 and 0 for a renderbuffer. */
    void (*attached)(GLenum textureTarget, GLuint texture);
    void (*deletedFramebuffers)(void);
    void (*deletedTextures)(GLsizei count, const GLuint *textures);
    void (*beforeRead)(void);
    void (*beforeGenerateMipmap)(void);
    /* Returns whether the capability is to be enabled. */
    bool (*capability)(GLenum capability, bool enable);
} GLHooksFramebufferObserver;
void GLHooks_SetFramebufferObserver(const GLHooksFramebufferObserver *observer);

void __attribute__((cdecl)) wrap_glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void __attribute__((cdecl)) wrap_glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz);
void __attribute__((cdecl)) wrap_glNormal3fv(const GLfloat *normal);
void __attribute__((cdecl)) wrap_glColor4ub(GLubyte red, GLubyte green,
                                             GLubyte blue, GLubyte alpha);
void __attribute__((cdecl)) wrap_glTexCoord2f(GLfloat s, GLfloat t);
void __attribute__((cdecl)) wrap_glMultiTexCoord2fARB(GLenum target, GLfloat s,
                                                       GLfloat t);
void __attribute__((cdecl)) wrap_glClientActiveTexture(GLenum texture);
void __attribute__((cdecl)) wrap_glEnableClientState(GLenum array);
void __attribute__((cdecl)) wrap_glDisableClientState(GLenum array);
void __attribute__((cdecl)) wrap_glVertexPointer(GLint size, GLenum type,
                                                  GLsizei stride,
                                                  const GLvoid *pointer);
void __attribute__((cdecl)) wrap_glNormalPointer(GLenum type, GLsizei stride,
                                                  const GLvoid *pointer);
void __attribute__((cdecl)) wrap_glColorPointer(GLint size, GLenum type,
                                                 GLsizei stride,
                                                 const GLvoid *pointer);
void __attribute__((cdecl)) wrap_glTexCoordPointer(GLint size, GLenum type,
                                                    GLsizei stride,
                                                    const GLvoid *pointer);
void __attribute__((cdecl)) wrap_glProgramEnvParameters4fvEXT(GLenum target, GLuint index,
                                                              GLsizei count,
                                                              const GLfloat *params);
void __attribute__((cdecl)) wrap_glProgramLocalParameter4fvARB(GLenum target, GLuint index,
                                                               const GLfloat *params);
