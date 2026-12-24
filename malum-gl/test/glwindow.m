// A window with a moving picture, drawn with OpenGL 3.2 through Mesa's EGL, and its frame times.
//
//   glwindow <libEGL.dylib> [--size WxH] [--frames N] [--interval 0|1] [--load L] [--resize]
//
// --load repeats the full-window draw L times (fill cost), --resize changes the window size half way.
// Every frame reads one pixel of the back buffer and checks it; exit status 1 if one was wrong.
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <mach/mach_time.h>

#include "glapi.h"

static double now_ms(void) {
    mach_timebase_info_data_t t;
    mach_timebase_info(&t);
    return (double)mach_absolute_time() * t.numer / t.denom / 1e6;
}

static int compare(const void *a, const void *b) {
    const double d = *(const double *)a - *(const double *)b;
    return d < 0 ? -1 : d > 0;
}

static GLuint program(void) {
    const char *vs = "#version 150\n"
                     "uniform vec4 box;\n"
                     "void main() { vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
                     "  gl_Position = vec4(mix(box.xy, box.zw, c), 0.0, 1.0); }\n";
    const char *fs = "#version 150\n"
                     "uniform vec4 tint; out vec4 color;\n"
                     "void main() { color = tint; }\n";
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    return p;
}

static void events(void) {
    for (NSEvent *e; (e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                              untilDate:nil
                                                 inMode:NSDefaultRunLoopMode
                                                dequeue:YES]);)
        [NSApp sendEvent:e];
}

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IONBF, 0);
    int width = 1280, height = 720, frames = 600, interval = 1, load = 1, resize = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &width, &height);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--interval") && i + 1 < argc) interval = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--load") && i + 1 < argc) load = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--resize")) resize = 1;
        else argc = 1;
    }
    if (argc < 2 || frames < 2 || width < 16 || height < 16) {
        fprintf(stderr, "usage: glwindow <libEGL.dylib> [--size WxH] [--frames N] [--interval 0|1] [--load L] [--resize]\n");
        return 2;
    }
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, width, height)
                                                       styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        CAMetalLayer *layer = [CAMetalLayer layer];
        layer.contentsScale = 1; // the drawable has the window's size in points: the size asked for
        layer.drawableSize = CGSizeMake(width, height);
        window.contentView.layer = layer;
        window.contentView.wantsLayer = YES;
        window.title = @"Malum OpenGL";
        [window makeKeyAndOrderFront:nil];
        [NSApp finishLaunching];
        [NSApp activateIgnoringOtherApps:YES];
        events();
        if (!glapi_egl_window(argv[1], (__bridge void *)layer, interval)) return 1;
        printf("%s | %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));

        GLuint vao, prog = program();
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glUseProgram(prog);
        const GLint box = glGetUniformLocation(prog, "box"), tint = glGetUniformLocation(prog, "tint");

        double *times = calloc(frames, sizeof *times), last = now_ms();
        int wrong = 0, w = 0, h = 0;
        for (int i = 0; i < frames; i++) @autoreleasepool {
            if (resize && i == frames / 2) {
                width = width * 3 / 4;
                height = height * 3 / 4;
                [window setContentSize:NSMakeSize(width, height)];
                layer.drawableSize = CGSizeMake(width, height);
            }
            events();
            glapi_surface_size(&w, &h);
            glViewport(0, 0, w, h);
            glClearColor(0, 0, .2f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            const float x = (i % 120) / 60.0f - 1.0f;
            for (int l = 0; l < load; l++) {
                glUniform4f(box, -1, -1, 1, 1);
                glUniform4f(tint, 0, .25f, .25f, 1);
                if (load > 1) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                glUniform4f(box, x, -.5f, x + .5f, .5f); // the moving bar
                glUniform4f(tint, 1, .5f, 0, 1);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
            unsigned char px[4] = {0};
            const int bar = (int)((x + .25f + 1) / 2 * w);
            if (bar < w) {
                glReadPixels(bar, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
                if (abs(px[0] - 255) > 2 || abs(px[1] - 128) > 2 || px[2] > 2) wrong++;
            }
            if (!glapi_swap()) {
                printf("swap failed at frame %d\n", i);
                return 1;
            }
            const double t = now_ms();
            times[i] = t - last;
            last = t;
        }
        const GLenum error = glGetError();
        glapi_surface_size(&w, &h);
        double sum = 0;
        for (int i = 1; i < frames; i++) sum += times[i];
        qsort(times + 1, frames - 1, sizeof *times, compare);
        printf("%d frames, surface %dx%d, swap interval %d, load %d\n", frames, w, h, interval, load);
        printf("frame time ms: mean %.2f, median %.2f, 99th %.2f, worst %.2f (%.1f fps)\n", sum / (frames - 1),
               times[frames / 2], times[(frames - 1) * 99 / 100], times[frames - 1], 1000 * (frames - 1) / sum);
        printf("wrong pixels in %d frames, GL error 0x%x\n", wrong, error);
        const int size_ok = w == width && h == height;
        if (!size_ok) printf("surface is %dx%d, window is %dx%d\n", w, h, width, height);
        // with swap interval 1 the display sets the pace: no run of frames is faster than it refreshes
        const double period = 1000.0 / (window.screen ?: NSScreen.mainScreen).maximumFramesPerSecond;
        const int paced = !interval || times[frames / 2] > 0.8 * period;
        printf("display refresh %.2f ms%s\n", period, paced ? "" : ": frames are NOT paced by the display");
        return wrong || error || !size_ok || !paced;
    }
}
