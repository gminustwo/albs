/* OpenGL 3.3 core functions, from the context through SDL_GL_GetProcAddress (gl_load.c): no OpenGL library is linked, so
 * the program starts where there is none. Types and constants come from SDL's headers. Include this, not SDL_opengl.h. */
#ifndef PWR_GL_LOAD_H
#define PWR_GL_LOAD_H
#include <SDL_opengl.h>

/* X(return type, name, (parameters)) */
#define ALBW_GL_FUNCS(X) \
    X(const GLubyte *, glGetString, (GLenum name)) \
    X(const GLubyte *, glGetStringi, (GLenum name, GLuint index)) \
    X(void, glGetIntegerv, (GLenum pname, GLint *data)) \
    X(GLenum, glGetError, (void)) \
    X(void, glViewport, (GLint x, GLint y, GLsizei w, GLsizei h)) \
    X(void, glDepthRange, (GLdouble n, GLdouble f)) \
    X(void, glScissor, (GLint x, GLint y, GLsizei w, GLsizei h)) \
    X(void, glEnable, (GLenum cap)) \
    X(void, glDisable, (GLenum cap)) \
    X(void, glBlendFunc, (GLenum s, GLenum d)) \
    X(void, glBlendFuncSeparate, (GLenum sc, GLenum dc, GLenum sa, GLenum da)) \
    X(void, glBlendEquationSeparate, (GLenum c, GLenum a)) \
    X(void, glBlendColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a)) \
    X(void, glColorMask, (GLboolean r, GLboolean g, GLboolean b, GLboolean a)) \
    X(void, glDepthMask, (GLboolean flag)) \
    X(void, glDepthFunc, (GLenum func)) \
    X(void, glStencilFunc, (GLenum func, GLint ref, GLuint mask)) \
    X(void, glStencilOp, (GLenum sfail, GLenum dpfail, GLenum dppass)) \
    X(void, glStencilMask, (GLuint mask)) \
    X(void, glCullFace, (GLenum mode)) \
    X(void, glFrontFace, (GLenum mode)) \
    X(void, glClearColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a)) \
    X(void, glClearDepth, (GLdouble d)) \
    X(void, glClearStencil, (GLint s)) \
    X(void, glClear, (GLbitfield mask)) \
    X(void, glClearBufferfv, (GLenum buffer, GLint drawbuffer, const GLfloat *value)) \
    X(void, glClearBufferfi, (GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil)) \
    X(void, glFinish, (void)) \
    X(void, glFlush, (void)) \
    X(void, glPixelStorei, (GLenum pname, GLint param)) \
    X(void, glReadPixels, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels)) \
    X(void, glReadBuffer, (GLenum src)) \
    X(void, glDrawBuffer, (GLenum buf)) \
    X(void, glDrawArrays, (GLenum mode, GLint first, GLsizei count)) \
    X(void, glDrawElements, (GLenum mode, GLsizei count, GLenum type, const void *indices)) \
    X(void, glDrawElementsBaseVertex, (GLenum mode, GLsizei count, GLenum type, const void *indices, GLint basevertex)) \
    /* textures */ \
    X(void, glGenTextures, (GLsizei n, GLuint *textures)) \
    X(void, glDeleteTextures, (GLsizei n, const GLuint *textures)) \
    X(void, glBindTexture, (GLenum target, GLuint texture)) \
    X(void, glActiveTexture, (GLenum texture)) \
    X(void, glTexImage2D, (GLenum target, GLint level, GLint internalformat, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void *pixels)) \
    X(void, glTexSubImage2D, (GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels)) \
    X(void, glTexParameteri, (GLenum target, GLenum pname, GLint param)) \
    X(void, glTexParameterf, (GLenum target, GLenum pname, GLfloat param)) \
    X(void, glTexParameterfv, (GLenum target, GLenum pname, const GLfloat *params)) \
    X(void, glTexBuffer, (GLenum target, GLenum internalformat, GLuint buffer)) \
    X(void, glGenerateMipmap, (GLenum target)) \
    X(void, glCopyTexSubImage2D, (GLenum target, GLint level, GLint x, GLint y, GLint sx, GLint sy, GLsizei w, GLsizei h)) \
    X(void, glGenSamplers, (GLsizei n, GLuint *samplers)) \
    X(void, glDeleteSamplers, (GLsizei n, const GLuint *samplers)) \
    X(void, glBindSampler, (GLuint unit, GLuint sampler)) \
    X(void, glSamplerParameteri, (GLuint sampler, GLenum pname, GLint param)) \
    X(void, glSamplerParameterf, (GLuint sampler, GLenum pname, GLfloat param)) \
    /* framebuffers */ \
    X(void, glGenFramebuffers, (GLsizei n, GLuint *framebuffers)) \
    X(void, glDeleteFramebuffers, (GLsizei n, const GLuint *framebuffers)) \
    X(void, glBindFramebuffer, (GLenum target, GLuint framebuffer)) \
    X(void, glFramebufferTexture2D, (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)) \
    X(GLenum, glCheckFramebufferStatus, (GLenum target)) \
    X(void, glBlitFramebuffer, (GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)) \
    X(void, glDrawBuffers, (GLsizei n, const GLenum *bufs)) \
    /* buffers, vertex arrays */ \
    X(void, glGenBuffers, (GLsizei n, GLuint *buffers)) \
    X(void, glDeleteBuffers, (GLsizei n, const GLuint *buffers)) \
    X(void, glBindBuffer, (GLenum target, GLuint buffer)) \
    X(void, glBindBufferBase, (GLenum target, GLuint index, GLuint buffer)) \
    X(void, glBindBufferRange, (GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size)) \
    X(void, glBufferData, (GLenum target, GLsizeiptr size, const void *data, GLenum usage)) \
    X(void, glBufferSubData, (GLenum target, GLintptr offset, GLsizeiptr size, const void *data)) \
    X(void *, glMapBufferRange, (GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)) \
    X(GLboolean, glUnmapBuffer, (GLenum target)) \
    X(void, glGenVertexArrays, (GLsizei n, GLuint *arrays)) \
    X(void, glDeleteVertexArrays, (GLsizei n, const GLuint *arrays)) \
    X(void, glBindVertexArray, (GLuint array)) \
    X(void, glEnableVertexAttribArray, (GLuint index)) \
    X(void, glDisableVertexAttribArray, (GLuint index)) \
    X(void, glVertexAttribPointer, (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer)) \
    X(void, glVertexAttribIPointer, (GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer)) \
    /* shaders */ \
    X(GLuint, glCreateShader, (GLenum type)) \
    X(void, glShaderSource, (GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length)) \
    X(void, glCompileShader, (GLuint shader)) \
    X(void, glGetShaderiv, (GLuint shader, GLenum pname, GLint *params)) \
    X(void, glGetShaderInfoLog, (GLuint shader, GLsizei size, GLsizei *length, GLchar *log)) \
    X(void, glDeleteShader, (GLuint shader)) \
    X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint program, GLuint shader)) \
    X(void, glBindAttribLocation, (GLuint program, GLuint index, const GLchar *name)) \
    X(void, glLinkProgram, (GLuint program)) \
    X(void, glGetProgramiv, (GLuint program, GLenum pname, GLint *params)) \
    X(void, glGetProgramInfoLog, (GLuint program, GLsizei size, GLsizei *length, GLchar *log)) \
    X(void, glDeleteProgram, (GLuint program)) \
    X(void, glUseProgram, (GLuint program)) \
    X(GLint, glGetUniformLocation, (GLuint program, const GLchar *name)) \
    X(GLuint, glGetUniformBlockIndex, (GLuint program, const GLchar *name)) \
    X(void, glUniformBlockBinding, (GLuint program, GLuint index, GLuint binding)) \
    X(void, glUniform1i, (GLint location, GLint v)) \
    X(void, glUniform4fv, (GLint location, GLsizei count, const GLfloat *v)) \
    /* sync */ \
    X(GLsync, glFenceSync, (GLenum condition, GLbitfield flags)) \
    X(GLenum, glClientWaitSync, (GLsync sync, GLbitfield flags, GLuint64 timeout)) \
    X(void, glWaitSync, (GLsync sync, GLbitfield flags, GLuint64 timeout)) \
    X(void, glDeleteSync, (GLsync sync)) \
    /* timer queries (core 3.3) */ \
    X(void, glGenQueries, (GLsizei n, GLuint *ids)) \
    X(void, glDeleteQueries, (GLsizei n, const GLuint *ids)) \
    X(void, glBeginQuery, (GLenum target, GLuint id)) \
    X(void, glEndQuery, (GLenum target)) \
    X(void, glGetQueryObjectiv, (GLuint id, GLenum pname, GLint *params)) \
    X(void, glGetQueryObjectui64v, (GLuint id, GLenum pname, GLuint64 *params))

#define X(ret, name, args) typedef ret (APIENTRY *albw_pfn_##name) args; extern albw_pfn_##name albw_##name;
ALBW_GL_FUNCS(X)
#undef X
/* the calls below go through the table */
#define glGetString albw_glGetString
#define glGetStringi albw_glGetStringi
#define glGetIntegerv albw_glGetIntegerv
#define glGetError albw_glGetError
#define glViewport albw_glViewport
#define glDepthRange albw_glDepthRange
#define glScissor albw_glScissor
#define glEnable albw_glEnable
#define glDisable albw_glDisable
#define glBlendFunc albw_glBlendFunc
#define glBlendFuncSeparate albw_glBlendFuncSeparate
#define glBlendEquationSeparate albw_glBlendEquationSeparate
#define glBlendColor albw_glBlendColor
#define glColorMask albw_glColorMask
#define glDepthMask albw_glDepthMask
#define glDepthFunc albw_glDepthFunc
#define glStencilFunc albw_glStencilFunc
#define glStencilOp albw_glStencilOp
#define glStencilMask albw_glStencilMask
#define glCullFace albw_glCullFace
#define glFrontFace albw_glFrontFace
#define glClearColor albw_glClearColor
#define glClearDepth albw_glClearDepth
#define glClearStencil albw_glClearStencil
#define glClear albw_glClear
#define glClearBufferfv albw_glClearBufferfv
#define glClearBufferfi albw_glClearBufferfi
#define glFinish albw_glFinish
#define glFlush albw_glFlush
#define glPixelStorei albw_glPixelStorei
#define glReadPixels albw_glReadPixels
#define glReadBuffer albw_glReadBuffer
#define glDrawBuffer albw_glDrawBuffer
#define glDrawArrays albw_glDrawArrays
#define glDrawElements albw_glDrawElements
#define glDrawElementsBaseVertex albw_glDrawElementsBaseVertex
#define glGenTextures albw_glGenTextures
#define glDeleteTextures albw_glDeleteTextures
#define glBindTexture albw_glBindTexture
#define glActiveTexture albw_glActiveTexture
#define glTexImage2D albw_glTexImage2D
#define glTexSubImage2D albw_glTexSubImage2D
#define glTexParameteri albw_glTexParameteri
#define glTexParameterf albw_glTexParameterf
#define glTexParameterfv albw_glTexParameterfv
#define glTexBuffer albw_glTexBuffer
#define glGenerateMipmap albw_glGenerateMipmap
#define glCopyTexSubImage2D albw_glCopyTexSubImage2D
#define glGenSamplers albw_glGenSamplers
#define glDeleteSamplers albw_glDeleteSamplers
#define glBindSampler albw_glBindSampler
#define glSamplerParameteri albw_glSamplerParameteri
#define glSamplerParameterf albw_glSamplerParameterf
#define glGenFramebuffers albw_glGenFramebuffers
#define glDeleteFramebuffers albw_glDeleteFramebuffers
#define glBindFramebuffer albw_glBindFramebuffer
#define glFramebufferTexture2D albw_glFramebufferTexture2D
#define glCheckFramebufferStatus albw_glCheckFramebufferStatus
#define glBlitFramebuffer albw_glBlitFramebuffer
#define glDrawBuffers albw_glDrawBuffers
#define glGenBuffers albw_glGenBuffers
#define glDeleteBuffers albw_glDeleteBuffers
#define glBindBuffer albw_glBindBuffer
#define glBindBufferBase albw_glBindBufferBase
#define glBindBufferRange albw_glBindBufferRange
#define glBufferData albw_glBufferData
#define glBufferSubData albw_glBufferSubData
#define glMapBufferRange albw_glMapBufferRange
#define glUnmapBuffer albw_glUnmapBuffer
#define glGenVertexArrays albw_glGenVertexArrays
#define glDeleteVertexArrays albw_glDeleteVertexArrays
#define glBindVertexArray albw_glBindVertexArray
#define glEnableVertexAttribArray albw_glEnableVertexAttribArray
#define glDisableVertexAttribArray albw_glDisableVertexAttribArray
#define glVertexAttribPointer albw_glVertexAttribPointer
#define glVertexAttribIPointer albw_glVertexAttribIPointer
#define glCreateShader albw_glCreateShader
#define glShaderSource albw_glShaderSource
#define glCompileShader albw_glCompileShader
#define glGetShaderiv albw_glGetShaderiv
#define glGetShaderInfoLog albw_glGetShaderInfoLog
#define glDeleteShader albw_glDeleteShader
#define glCreateProgram albw_glCreateProgram
#define glAttachShader albw_glAttachShader
#define glBindAttribLocation albw_glBindAttribLocation
#define glLinkProgram albw_glLinkProgram
#define glGetProgramiv albw_glGetProgramiv
#define glGetProgramInfoLog albw_glGetProgramInfoLog
#define glDeleteProgram albw_glDeleteProgram
#define glUseProgram albw_glUseProgram
#define glGetUniformLocation albw_glGetUniformLocation
#define glGetUniformBlockIndex albw_glGetUniformBlockIndex
#define glUniformBlockBinding albw_glUniformBlockBinding
#define glUniform1i albw_glUniform1i
#define glUniform4fv albw_glUniform4fv
#define glFenceSync albw_glFenceSync
#define glClientWaitSync albw_glClientWaitSync
#define glWaitSync albw_glWaitSync
#define glDeleteSync albw_glDeleteSync
#define glGenQueries albw_glGenQueries
#define glDeleteQueries albw_glDeleteQueries
#define glBeginQuery albw_glBeginQuery
#define glEndQuery albw_glEndQuery
#define glGetQueryObjectiv albw_glGetQueryObjectiv
#define glGetQueryObjectui64v albw_glGetQueryObjectui64v

/* every function from the current context; 0 when one is missing (its name in *missing) */
int albw_gl_load(const char **missing);
/* the context's version (e.g. 33, 46) and whether it has an extension */
int albw_gl_version(void);
int albw_gl_has(const char *ext);
/* a program from vertex and fragment GLSL written for Vulkan (shaders/): their #version line is replaced by `header`
   (e.g. "#version 330 core"), VARYING(n) is defined empty (GLSL 3.30 matches varyings by name) and gl_VertexIndex is
   gl_VertexID. 0 on failure, logged with `name`. */
GLuint albw_gl_program(const char *name, const char *header, const char *vs, const char *fs);
/* the same in steps: one shader (header NULL: src as it is, its own #version line kept), and a program of two */
GLuint albw_gl_shader(const char *name, GLenum type, const char *header, const char *src);
GLuint albw_gl_link(const char *name, GLuint vs, GLuint fs);
#ifdef __SWITCH__
#include "albw_gl_lock.h"   /* its driver takes one thread at a time: each call under a lock */
#endif
#endif
