/* Minimal OpenGL 4.3 core loader for Windows: only what the renderer uses. */
#ifndef GLLOAD_H
#define GLLOAD_H
#include <windows.h>
#include <GL/gl.h>
#include <stddef.h>
#include <stdint.h>

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_SHADER_STORAGE_BUFFER 0x90D2
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_TEXTURE0 0x84C0
#define GL_R8UI 0x8232
#define GL_R16UI 0x8234
#define GL_RED_INTEGER 0x8D94
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#define GL_ARRAY_BUFFER 0x8892
#define GL_STREAM_DRAW 0x88E0
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RGBA8 0x8058
#define GL_RGBA32F 0x8814
#define GL_COLOR_ATTACHMENT1 0x8CE1

#define GLFUNCS(X) \
    X(GLuint, glCreateShader, (GLenum t)) \
    X(void, glShaderSource, (GLuint s, GLsizei n, const GLchar *const *src, const GLint *len)) \
    X(void, glCompileShader, (GLuint s)) \
    X(void, glGetShaderiv, (GLuint s, GLenum p, GLint *v)) \
    X(void, glGetShaderInfoLog, (GLuint s, GLsizei n, GLsizei *len, GLchar *log)) \
    X(void, glDeleteShader, (GLuint s)) \
    X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint p, GLuint s)) \
    X(void, glLinkProgram, (GLuint p)) \
    X(void, glGetProgramiv, (GLuint p, GLenum e, GLint *v)) \
    X(void, glGetProgramInfoLog, (GLuint p, GLsizei n, GLsizei *len, GLchar *log)) \
    X(void, glUseProgram, (GLuint p)) \
    X(GLint, glGetUniformLocation, (GLuint p, const GLchar *name)) \
    X(void, glUniform1i, (GLint l, GLint v)) \
    X(void, glUniform2f, (GLint l, GLfloat a, GLfloat b)) \
    X(void, glGenBuffers, (GLsizei n, GLuint *b)) \
    X(void, glBindBuffer, (GLenum t, GLuint b)) \
    X(void, glBufferData, (GLenum t, GLsizeiptr n, const void *d, GLenum u)) \
    X(void, glBufferSubData, (GLenum t, GLintptr o, GLsizeiptr n, const void *d)) \
    X(void, glBindBufferBase, (GLenum t, GLuint i, GLuint b)) \
    X(void, glGenVertexArrays, (GLsizei n, GLuint *a)) \
    X(void, glBindVertexArray, (GLuint a)) \
    X(void, glActiveTexture, (GLenum t))     X(void, glVertexAttribPointer, (GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void *p))     X(void, glEnableVertexAttribArray, (GLuint i))     X(void, glGenFramebuffers, (GLsizei n, GLuint *f))     X(void, glBindFramebuffer, (GLenum t, GLuint f))     X(void, glFramebufferTexture2D, (GLenum t, GLenum a, GLenum tt, GLuint tex, GLint level))     X(GLenum, glCheckFramebufferStatus, (GLenum t))     X(void, glBlitFramebuffer, (GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield m, GLenum f))     X(void, glUniform1iv, (GLint l, GLsizei n, const GLint *v)) \
    X(void, glDrawBuffers, (GLsizei n, const GLenum *b)) \
    X(void, glClearBufferfv, (GLenum b, GLint i, const GLfloat *v)) \
    X(void, glDisablei, (GLenum c, GLuint i)) \
    X(void, glCopyImageSubData, (GLuint s, GLenum st, GLint sl, GLint sx, GLint sy, GLint sz, GLuint d, GLenum dt, GLint dl, GLint dx, GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei dd))

#define GLDECL(ret, name, args) typedef ret (APIENTRY *PFN_##name) args; extern PFN_##name name;
GLFUNCS(GLDECL)
#undef GLDECL

/* Creates a 4.3 core context on the window's DC. Returns 0 on failure (message on stderr). */
int gl_create_context(HWND hwnd, HDC *dc_out, HGLRC *rc_out);
void gl_swap_interval(int n);

#endif
