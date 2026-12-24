# malum-gl: accelerated OpenGL through Mesa

OpenGL 4.6 core for programs that are pointed at these libraries: Mesa's Zink on Turnip, with EGL
windows on a `CAMetalLayer`. OpenGL.framework and the desktop are not touched.

Build: `build_gl_macos.sh` (add `--host-test` to run it on this Mac over Lavapipe). Output: `build/gl/out`.

- `vk_shim.c`: the `libvulkan.1.dylib` Zink opens; forwards to the driver next to it, or `MALUM_GL_ICD`.
- `0001-zink-egl-windows-on-macos.patch`: EGL without DRM devices, window surfaces from a CAMetalLayer,
  Zink's Metal surface, and Mesa's Metal WSI for Turnip.
- `test/glprobe`: fixed pictures checked by read-back, through OpenGL.framework (`cgl`) or EGL.
- `test/glwindow`: moving picture in a window, frame times, pixel check, `--resize`.

Presentation copies each frame: Turnip renders to an image, copies it to host memory, and a Metal blit
(through the system's Metal driver) puts it into the drawable. Zero-copy IOSurface images are not done.

## Why not Apple's OpenGL renderer

`AppleMetalOpenGLRenderer` (macOS 27.2) accepts a Metal device only if its vendor name is AMD/ATI, NVIDIA
or Intel, or it supports family Apple5 or later. It hands shaders to Metal as GLIR
(`-newFunctionWithGLCoreIR:inputsDescription:functionType:`), Apple's serialized GLSL IR, which the generic
compiler only wraps; turning it into GPU code is the vendor compiler's work (AGXCompilerCore knows a GLIR
token; this last point is inferred, not traced). Our plug-in would need its own translator for an
undocumented IR, so we do not take that way.
