# Minecraft on the Q8B: which way to the GPU

Release looked at: Minecraft Java 26.4.1 (its public version description: LWJGL 3.4.3-mojang, SDL 3, Java 25).
The game itself was not downloaded or run; no account was used.

## Take the Vulkan path

`malum-gl/check_lwjgl.sh` loads the release's LWJGL and SDL3, unchanged, on the libraries of `malum-gl`. On this Mac,
over Lavapipe and over Turnip with a fake GPU: SDL window, Vulkan instance and surface, a device with the required
extensions and features below, a 3-image swapchain (zero-copy), a submission without commands and a timeline wait.
Nothing was drawn by LWJGL, and nothing of this has run on the board yet.

| Required by the game's Vulkan renderer (from a public crash log, may be incomplete) | Turnip A690 |
|---|---|
| Vulkan 1.2 (Mojang's system requirements name 1.3) | 1.3 |
| `VK_KHR_swapchain`, `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2`, `VK_KHR_push_descriptor` | yes |
| `dynamicRendering`, `synchronization2`, `timelineSemaphore`, `hostQueryReset` | yes (timelines emulated) |

Sources (unverified web content): <https://bugs.mojang.com/api/issue-attachment-get?attachmentId=569395>,
<https://mojira.dev/MC-307399>, <https://www.minecraft.net/en-us/article/minecraft-java-edition-system-requirements>.

## Start options

The game loads MoltenVK from its own LWJGL jar unless told otherwise. Both are needed:

- JVM argument: `-Dorg.lwjgl.vulkan.libname=/Users/Shared/malum-gl/out/libvulkan.1.dylib`
- environment: `SDL_VULKAN_LIBRARY=/Users/Shared/malum-gl/out/libvulkan.1.dylib`. A launcher profile has no field for
  it: give the profile a small script as its Java executable that exports it and runs the real `java "$@"`.

In the game, the graphics API setting must be Vulkan. `MALUM_WSI_LOG=1` shows the swapchain's path and times.

## Why not OpenGL

The game's OpenGL mode cannot reach Mesa this way. SDL 3.4 on macOS makes desktop GL contexts with Apple's CGL: with
a core 3.3 profile it never touched our EGL, also with `SDL_VIDEO_FORCE_EGL=1` (seen with the release's
`libSDL3.dylib`; only an ES profile went to EGL). CGL gives Apple's software renderer here. Changing that needs a
patched SDL3 (`-Dorg.lwjgl.sdl.libname`) and EGL window surfaces on a plain `CALayer`; not done, since the Vulkan
path is shorter (no Zink) and needs nothing patched. A `libGL.dylib` would have no user, so none is built.

## Open

- Speed on the board is unknown. 60 fps at 1080p is not shown by anything here.
- Swapchain images are linear; whether that costs the game's last passes much has to be measured (`MALUM_WSI_COPY=1`
  for comparison).
- Java 25 for arm64 comes with the launcher; the check used OpenJDK 21.
