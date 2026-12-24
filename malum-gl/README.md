# malum-gl: accelerated OpenGL through Mesa

OpenGL 4.6 core for programs that are pointed at these libraries: Mesa's Zink on Turnip, with EGL
windows on a `CAMetalLayer`. OpenGL.framework and the desktop are not touched.

Build: `build_gl_macos.sh` (add `--host-test` to run it on this Mac over Lavapipe). Output: `build/gl/out`.

- `vk_shim.c`: the `libvulkan.1.dylib` Zink opens; forwards to the driver next to it, or `MALUM_GL_ICD`.
- `0001-zink-egl-windows-on-macos.patch`: EGL without DRM devices, window surfaces from a CAMetalLayer,
  Zink's Metal surface, and Mesa's Metal WSI for Turnip.
- `0002-wsi-metal-iosurface-swapchain.patch`: zero-copy presentation, below.
- `test/glprobe`: fixed pictures checked by read-back, through OpenGL.framework (`cgl`) or EGL.
- `test/glwindow`: moving picture in a window, frame times, pixel check, `--resize`, `--expect-surfaces`,
  time per stage, at most 19 s a run (`--seconds`, `--no-check`).

- `check_lwjgl.sh`: the LWJGL and SDL3 of a game release on these libraries, over Vulkan; start options in
  `docs/research/2026-12-24-q8b-minecraft-start.md`.

## Presentation

With `0002-wsi-metal-iosurface-swapchain.patch` the swapchain images of a window are IOSurfaces that
Turnip renders into (linear, imported through `drmMalumSurfaceFD`), and a layer over the CAMetalLayer
shows them as its contents: no copy, for OpenGL and Vulkan windows. This also needs
`../malum-vk/turnip/0005`.

- The CAMetalLayer's own drawables cannot be the images: with three drawables a fourth surface appears
  after some hundred frames (seen on macOS 27.2), and a VkImage cannot move to other memory.
- A frame is shown after its fence. With swap interval 1 at most one per refresh (`CVDisplayLink`).
- `MALUM_WSI_COPY=1` keeps the old path (copy to host memory, Metal blit into the drawable); it is also
  taken for formats other than BGRA8, and if the surfaces cannot be made. `MALUM_WSI_LOG=1` says which
  path a swapchain took.
- On this Mac the path is tested over Lavapipe (host pointer import), where `glwindow --expect-surfaces`
  reads the picture back from the shown surface. Not yet seen on a screen with Turnip.
- A CPU reader of a shown surface (screenshots without the GPU) must invalidate its caches.

## Why not Apple's OpenGL renderer

`AppleMetalOpenGLRenderer` (macOS 27.2) accepts a Metal device only if its vendor name is AMD/ATI, NVIDIA
or Intel, or it supports family Apple5 or later. It hands shaders to Metal as GLIR
(`-newFunctionWithGLCoreIR:inputsDescription:functionType:`), Apple's serialized GLSL IR, which the generic
compiler only wraps; turning it into GPU code is the vendor compiler's work (AGXCompilerCore knows a GLIR
token; this last point is inferred, not traced). Our plug-in would need its own translator for an
undocumented IR, so we do not take that way.
