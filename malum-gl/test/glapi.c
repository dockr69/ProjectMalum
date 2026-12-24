#define GLAPI_IMPLEMENTATION
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

#include "glapi.h"

#define GLAPI_DEFINE(f) __typeof__(&f) p_##f;
GLAPI_FUNCTIONS(GLAPI_DEFINE)

typedef void *(*get_proc)(const char *);

static void *framework_proc(const char *name) { return dlsym(RTLD_DEFAULT, name); }

static int load(get_proc get) {
    int ok = 1;
#define GLAPI_LOAD(f)                                 \
    if (!(p_##f = (__typeof__(&f))get(#f))) {         \
        printf("missing entry point %s\n", #f);       \
        ok = 0;                                       \
    }
    GLAPI_FUNCTIONS(GLAPI_LOAD)
    return ok;
}

int glapi_cgl(void) {
    const CGLPixelFormatAttribute attrs[] = {kCGLPFAOpenGLProfile,
                                             (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core,
                                             kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj format = 0;
    CGLContextObj context = 0;
    GLint count = 0;
    CGLError e = CGLChoosePixelFormat(attrs, &format, &count);
    if (!format || (e = CGLCreateContext(format, 0, &context)) || (e = CGLSetCurrentContext(context))) {
        printf("CGL: %s\n", CGLErrorString(e));
        return 0;
    }
    return load(framework_proc);
}

/* EGL, declared here: macOS ships no EGL headers. */
typedef void *EGLDisplay, *EGLConfig, *EGLContext;
typedef int32_t EGLint;
enum {
    EGL_NONE = 0x3038, EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_BIT = 0x0008, EGL_OPENGL_API = 0x30A2,
    EGL_CONTEXT_MAJOR_VERSION = 0x3098, EGL_CONTEXT_MINOR_VERSION = 0x30FB,
    EGL_CONTEXT_OPENGL_PROFILE_MASK = 0x30FD, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT = 1,
    EGL_PLATFORM_SURFACELESS_MESA = 0x31DD, EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 1, EGL_WINDOW_BIT = 4, EGL_DEPTH_SIZE = 0x3025,
};

static void *egl_display, *egl_surface;
static unsigned (*egl_swap)(void *, void *);
static unsigned (*egl_query)(void *, void *, int, int *);

static unsigned (*egl_current)(void *, void *, void *, void *);
static unsigned (*egl_destroy)(void *, void *);
static unsigned (*egl_terminate)(void *);

void glapi_close(void) {
    if (!egl_display) return;
    egl_current(egl_display, 0, 0, 0);
    if (egl_surface) egl_destroy(egl_display, egl_surface);
    egl_terminate(egl_display);
    egl_display = egl_surface = 0;
}

int glapi_swap(void) { return egl_surface && egl_swap(egl_display, egl_surface); }

void glapi_surface_size(int *width, int *height) {
    egl_query(egl_display, egl_surface, 0x3057 /* EGL_WIDTH */, width);
    egl_query(egl_display, egl_surface, 0x3056 /* EGL_HEIGHT */, height);
}

int glapi_egl(const char *path) { return glapi_egl_window(path, 0, 0); }

int glapi_egl_window(const char *path, void *layer, int interval) {
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        printf("EGL: %s\n", dlerror());
        return 0;
    }
#define EGL_SYM(type, name, args)               \
    type(*name) args = (type(*) args)dlsym(lib, #name); \
    if (!name) {                                \
        printf("EGL: no %s\n", #name);          \
        return 0;                               \
    }
    EGL_SYM(void *, eglGetProcAddress, (const char *))
    EGL_SYM(unsigned, eglInitialize, (EGLDisplay, EGLint *, EGLint *))
    EGL_SYM(unsigned, eglBindAPI, (unsigned))
    EGL_SYM(unsigned, eglChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *))
    EGL_SYM(EGLContext, eglCreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *))
    EGL_SYM(unsigned, eglMakeCurrent, (EGLDisplay, void *, void *, EGLContext))
    EGL_SYM(EGLint, eglGetError, (void))
    EGL_SYM(void *, eglCreateWindowSurface, (EGLDisplay, EGLConfig, void *, const EGLint *))
    EGL_SYM(unsigned, eglSwapInterval, (EGLDisplay, EGLint))
    EGL_SYM(unsigned, eglSwapBuffers, (void *, void *))
    EGL_SYM(unsigned, eglQuerySurface, (void *, void *, int, int *))
    EGL_SYM(unsigned, eglDestroySurface, (void *, void *))
    EGL_SYM(unsigned, eglTerminate, (void *))
    EGLDisplay (*get_display)(unsigned, void *, const intptr_t *) =
        (EGLDisplay(*)(unsigned, void *, const intptr_t *))eglGetProcAddress("eglGetPlatformDisplay");
    EGLDisplay display = get_display ? get_display(EGL_PLATFORM_SURFACELESS_MESA, 0, 0) : 0;
    EGLint major, minor, n = 0;
    EGLConfig config = 0;
    if (!display || !eglInitialize(display, &major, &minor)) {
        printf("EGL: no display (0x%x)\n", eglGetError());
        return 0;
    }
    const EGLint choose[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE,
                             layer ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT, EGL_DEPTH_SIZE, 24, EGL_NONE};
    const EGLint core[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2,
                           EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext context = 0;
    if (!eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(display, choose, &config, 1, &n) || !n ||
        !(context = eglCreateContext(display, config, 0, core)) ||
        (layer && !(egl_surface = eglCreateWindowSurface(display, config, layer, 0))) ||
        !eglMakeCurrent(display, egl_surface, egl_surface, context)) {
        printf("EGL: no context (0x%x)\n", eglGetError());
        return 0;
    }
    egl_display = display;
    egl_swap = eglSwapBuffers;
    egl_query = eglQuerySurface;
    egl_current = (unsigned (*)(void *, void *, void *, void *))eglMakeCurrent;
    egl_destroy = eglDestroySurface;
    egl_terminate = eglTerminate;
    if (layer) eglSwapInterval(display, interval);
    return load((get_proc)eglGetProcAddress);
}
