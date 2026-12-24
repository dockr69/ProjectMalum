/* The GL entry points the test programs use, fetched at run time, so one program can draw through
 * OpenGL.framework or through an EGL library. */
#ifndef MALUM_GL_TEST_GLAPI_H
#define MALUM_GL_TEST_GLAPI_H
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>

#define GLAPI_FUNCTIONS(X) \
    X(glAttachShader) X(glBindAttribLocation) X(glBindBuffer) X(glBindBufferBase) X(glBindFramebuffer) \
    X(glBindRenderbuffer) X(glBindTexture) X(glBindVertexArray) X(glBufferData) X(glBufferSubData) \
    X(glCheckFramebufferStatus) X(glClear) X(glClearColor) X(glClientWaitSync) X(glCompileShader) \
    X(glCreateProgram) X(glCreateShader) X(glDepthFunc) X(glDisable) X(glDrawArrays) X(glEnable) \
    X(glEnableVertexAttribArray) X(glFenceSync) X(glFinish) X(glFramebufferRenderbuffer) \
    X(glFramebufferTexture2D) X(glGenBuffers) X(glGenFramebuffers) X(glGenRenderbuffers) X(glGenTextures) \
    X(glGenVertexArrays) X(glGetError) X(glGetIntegerv) X(glGetProgramiv) X(glGetShaderInfoLog) \
    X(glGetShaderiv) X(glGetString) X(glGetUniformBlockIndex) X(glGetUniformLocation) X(glLinkProgram) \
    X(glMapBufferRange) X(glReadPixels) X(glRenderbufferStorage) X(glShaderSource) X(glTexImage2D) \
    X(glTexParameteri) X(glUniform1i) X(glUniformBlockBinding) X(glUnmapBuffer) X(glUseProgram) \
    X(glVertexAttribPointer) X(glViewport) X(glUniform4f) X(glScissor)

#define GLAPI_DECLARE(f) extern __typeof__(&f) p_##f;
GLAPI_FUNCTIONS(GLAPI_DECLARE)
#undef GLAPI_DECLARE

/* make a core profile context current and fill the pointers; 0 on failure (reason printed) */
int glapi_cgl(void);
int glapi_egl(const char *libEGL);
/* the same with a CAMetalLayer as the window; interval 1 waits for the display, 0 does not */
int glapi_egl_window(const char *libEGL, void *caMetalLayer, int interval);
int glapi_swap(void);
/* destroys the window surface and the display: the swapchain goes with them */
void glapi_close(void);
void glapi_surface_size(int *width, int *height);

#ifndef GLAPI_IMPLEMENTATION
#define glAttachShader p_glAttachShader
#define glBindAttribLocation p_glBindAttribLocation
#define glBindBuffer p_glBindBuffer
#define glBindBufferBase p_glBindBufferBase
#define glBindFramebuffer p_glBindFramebuffer
#define glBindRenderbuffer p_glBindRenderbuffer
#define glBindTexture p_glBindTexture
#define glBindVertexArray p_glBindVertexArray
#define glBufferData p_glBufferData
#define glBufferSubData p_glBufferSubData
#define glCheckFramebufferStatus p_glCheckFramebufferStatus
#define glClear p_glClear
#define glClearColor p_glClearColor
#define glClientWaitSync p_glClientWaitSync
#define glCompileShader p_glCompileShader
#define glCreateProgram p_glCreateProgram
#define glCreateShader p_glCreateShader
#define glDepthFunc p_glDepthFunc
#define glDisable p_glDisable
#define glDrawArrays p_glDrawArrays
#define glEnable p_glEnable
#define glEnableVertexAttribArray p_glEnableVertexAttribArray
#define glFenceSync p_glFenceSync
#define glFinish p_glFinish
#define glFramebufferRenderbuffer p_glFramebufferRenderbuffer
#define glFramebufferTexture2D p_glFramebufferTexture2D
#define glGenBuffers p_glGenBuffers
#define glGenFramebuffers p_glGenFramebuffers
#define glGenRenderbuffers p_glGenRenderbuffers
#define glGenTextures p_glGenTextures
#define glGenVertexArrays p_glGenVertexArrays
#define glGetError p_glGetError
#define glGetIntegerv p_glGetIntegerv
#define glGetProgramiv p_glGetProgramiv
#define glGetShaderInfoLog p_glGetShaderInfoLog
#define glGetShaderiv p_glGetShaderiv
#define glGetString p_glGetString
#define glGetUniformBlockIndex p_glGetUniformBlockIndex
#define glGetUniformLocation p_glGetUniformLocation
#define glLinkProgram p_glLinkProgram
#define glMapBufferRange p_glMapBufferRange
#define glReadPixels p_glReadPixels
#define glScissor p_glScissor
#define glRenderbufferStorage p_glRenderbufferStorage
#define glShaderSource p_glShaderSource
#define glTexImage2D p_glTexImage2D
#define glTexParameteri p_glTexParameteri
#define glUniform1i p_glUniform1i
#define glUniformBlockBinding p_glUniformBlockBinding
#define glUnmapBuffer p_glUnmapBuffer
#define glUseProgram p_glUseProgram
#define glVertexAttribPointer p_glVertexAttribPointer
#define glViewport p_glViewport
#define glUniform4f p_glUniform4f
#endif
#endif
