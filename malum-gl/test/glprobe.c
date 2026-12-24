/* OpenGL probe: draws known pictures and checks them by read-back.
 *
 *   glprobe cgl                 through OpenGL.framework (any renderer)
 *   glprobe egl <libEGL.dylib>  through that EGL (Mesa/Zink), surfaceless, no window
 *
 * Both paths run the same checks, so Apple's OpenGL is the reference for Mesa's.
 * Exit status 0 only if every check passed. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glapi.h"

static int failed, checks;

static void check(int ok, const char *name) {
    checks++;
    if (!ok) failed++;
    printf("  %-44s %s\n", name, ok ? "ok" : "FAILED");
}

static int near(const unsigned char *p, int r, int g, int b) {
    return abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2;
}

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        glGetShaderInfoLog(s, sizeof log, 0, log);
        printf("  shader: %s\n", log);
    }
    return s;
}

static const char *kVs =
    "#version 150\n"
    "in vec3 pos; in vec2 uv; out vec2 v_uv;\n"
    "layout(std140) uniform Block { vec4 shift; vec4 tint; };\n"
    "void main() { v_uv = uv; gl_Position = vec4(pos + shift.xyz, 1.0); }\n";
static const char *kFs =
    "#version 150\n"
    "in vec2 v_uv; out vec4 color;\n"
    "uniform sampler2D tex;\n"
    "layout(std140) uniform Block { vec4 shift; vec4 tint; };\n"
    "void main() { color = texture(tex, v_uv) * tint; }\n";

/* A rectangle from (x0,y0) to (x1,y1) at depth z, both texture coordinates fixed at (u,0.5). */
static void rect(float x0, float y0, float x1, float y1, float z, float u) {
    const float v[] = {x0, y0, z, u, .5f, x1, y0, z, u, .5f, x1, y1, z, u, .5f,
                       x0, y0, z, u, .5f, x1, y1, z, u, .5f, x0, y1, z, u, .5f};
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

static void draw_checks(void) {
    enum { W = 64, H = 64 };
    GLuint color, depth, fbo, tex, vao, vbo, ubo, prog;
    unsigned char px[4];
    GLint linked = 0, major = 0, minor = 0, mask = 0;

    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
    check(major > 3 || (major == 3 && minor >= 2), "context is GL 3.2 or later");
    check(mask & GL_CONTEXT_CORE_PROFILE_BIT, "core profile");

    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer complete");

    glViewport(0, 0, W, H);
    glClearColor(1, .5f, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 255, 128, 0), "clear reads back");

    prog = glCreateProgram();
    glAttachShader(prog, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog, compile(GL_FRAGMENT_SHADER, kFs));
    glBindAttribLocation(prog, 0, "pos");
    glBindAttribLocation(prog, 1, "uv");
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    check(linked, "program links");
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "tex"), 0);

    const unsigned char texels[8] = {255, 0, 0, 255, 0, 255, 0, 255}; /* red, green */
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    float block[8] = {0, 0, 0, 0, 1, 1, 1, 1};
    glGenBuffers(1, &ubo);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof block, block, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
    glUniformBlockBinding(prog, glGetUniformBlockIndex(prog, "Block"), 0);

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 3, GL_FLOAT, 0, 20, (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, 0, 20, (void *)12);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    rect(-1, -1, 0, 0, 0.0f, .25f);  /* near, red, lower left */
    rect(-1, -1, 1, 1, 0.5f, .75f);  /* far, green, everywhere */
    glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 255, 0, 0), "textured triangles, depth keeps the near one");
    glReadPixels(50, 50, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 0, 255, 0), "textured triangles, the far one elsewhere");

    /* two draws with a uniform buffer update between them: both must keep their own values */
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    rect(-1, -1, 0, 1, 0, .25f);
    const float moved[8] = {1, 0, 0, 0, .5f, 1, 1, 1};
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof moved, moved);
    rect(-1, -1, 0, 1, 0, .25f);
    glReadPixels(10, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 255, 0, 0), "uniform buffer, first draw");
    glReadPixels(50, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 128, 0, 0), "uniform buffer, second draw after update");

    /* sample the picture just rendered into a second framebuffer */
    GLuint color2, fbo2;
    glGenTextures(1, &color2);
    glBindTexture(GL_TEXTURE_2D, color2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glGenFramebuffers(1, &fbo2);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color2, 0);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const float plain[8] = {0, 0, 0, 0, 1, 1, 1, 1};
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof plain, plain);
    glClear(GL_COLOR_BUFFER_BIT);
    rect(-1, -1, 1, 1, 0, .25f); /* samples the left half of the first picture: red */
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(near(px, 255, 0, 0), "render to texture, then sample it");

    /* read-back through a pixel pack buffer and a fence */
    GLuint pbo;
    glGenBuffers(1, &pbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    glBufferData(GL_PIXEL_PACK_BUFFER, W * H * 4, 0, GL_STREAM_READ);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    GLenum waited = glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 5000000000ull);
    const unsigned char *map = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, W * H * 4, GL_MAP_READ_BIT);
    check((waited == GL_ALREADY_SIGNALED || waited == GL_CONDITION_SATISFIED) && map &&
              near(map + (32 * W + 32) * 4, 255, 0, 0),
          "read-back through a buffer after a fence");
    if (map) glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    check(glGetError() == GL_NO_ERROR, "no GL error");
}

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc < 2 || (strcmp(argv[1], "cgl") && strcmp(argv[1], "egl")) || (argv[1][0] == 'e' && argc < 3)) {
        fprintf(stderr, "usage: glprobe cgl | glprobe egl <libEGL.dylib>\n");
        return 2;
    }
    if (!(argv[1][0] == 'c' ? glapi_cgl() : glapi_egl(argv[2]))) return 1;
    printf("%s | %s | %s\n", (const char *)glGetString(GL_VENDOR), (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));
    draw_checks();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
