#!/bin/bash
# Accelerated OpenGL for programs that are pointed at it: Mesa's Zink on Turnip, with EGL windows on
# CAMetalLayer. Nothing is installed; OpenGL.framework and the desktop stay as they are.
#
#   build_gl_macos.sh               builds $MALUM_GL_WORK/out: libEGL, libgallium, libvulkan (vk_shim.c),
#                                   Turnip with window-system support, libdrm, glprobe, glwindow
#   build_gl_macos.sh --host-test   also builds Lavapipe from the same tree and runs both programs on this Mac
#
# Environment: MESA_PIN (git checkout holding the pinned commit, default ~/Downloads/mesa-pin),
#   MALUM_GL_WORK (default <repo>/build/gl), LIBDRM_DIR (unpacked libdrm-2.4.124 as build_turnip_macos.sh
#   leaves it, default ~/Downloads/malum-turnip/libdrm-2.4.124), LLVM_CONFIG (--host-test only).
# Needs: meson with mako and PyYAML (on PATH), ninja, Homebrew bison, glslangValidator, Apple clang.
set -euo pipefail

HOST_TEST=0
[ "${1:-}" = "--host-test" ] && HOST_TEST=1
HERE="$(cd "$(dirname "$0")" && pwd)"
VK="$(cd "$HERE/../malum-vk" && pwd)"
MESA_PIN="${MESA_PIN:-$HOME/Downloads/mesa-pin}"
MESA_COMMIT=8deb2050a6269f166f66db934d8d6bb0ff1f6c37
WORK="${MALUM_GL_WORK:-$HERE/../build/gl}"
LIBDRM_DIR="${LIBDRM_DIR:-$HOME/Downloads/malum-turnip/libdrm-2.4.124}"
[ -d /opt/homebrew/opt/bison/bin ] && export PATH="/opt/homebrew/opt/bison/bin:$PATH"
mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd)"

# ---- the Mesa tree: pin, the Turnip patches, then the window patch ----
MESA="$WORK/mesa"
if [ ! -d "$MESA" ]; then
    mkdir "$MESA"
    git -C "$MESA_PIN" archive "$MESA_COMMIT" | tar -x -C "$MESA"
    for p in "$VK"/turnip/0001-*.patch "$VK"/turnip/0003-*.patch "$VK"/turnip/0004-*.patch "$VK"/turnip/0005-*.patch \
        "$HERE"/0001-zink-egl-windows-on-macos.patch "$HERE"/0002-wsi-metal-iosurface-swapchain.patch; do
        patch -s -d "$MESA" -p1 < "$p"
    done
fi

# ---- libdrm: headers from libdrm (MIT), the code is ours ----
PREFIX="$WORK/prefix"
mkdir -p "$PREFIX/include/libdrm" "$PREFIX/lib/pkgconfig"
cp "$LIBDRM_DIR"/include/drm/*.h "$PREFIX/include/libdrm/"
cp "$LIBDRM_DIR/xf86drm.h" "$LIBDRM_DIR/xf86drmMode.h" "$PREFIX/include/"
cat > "$PREFIX/lib/pkgconfig/libdrm.pc" <<PC
prefix=$PREFIX
Name: libdrm
Description: libdrm subset over the Malum A690 accelerator
Version: 2.4.124
Libs: -L\${prefix}/lib -ldrm
Cflags: -I\${prefix}/include -I\${prefix}/include/libdrm
PC
CFLAGS=(-std=c11 -arch arm64 -O2 -Wall -Wextra -Werror)
clang "${CFLAGS[@]}" -I "$PREFIX/include" -I "$PREFIX/include/libdrm" -I "$VK" -dynamiclib \
    -install_name @rpath/libdrm.dylib "$VK/libdrm_malum.c" "$VK/malum_msm.c" "$VK/malum_msm_iokit.c" \
    -framework IOKit -o "$PREFIX/lib/libdrm.dylib"

# ---- two builds: Mesa's GL frontends must not see libdrm, Turnip needs it ----
COMMON=(-Dbuildtype=release -Dplatforms=macos -Dglx=disabled -Dgbm=disabled -Dllvm=disabled -Dvideo-codecs=
    -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dshader-cache=disabled
    -Dspirv-tools=disabled)
[ -f "$WORK/gl-build/build.ninja" ] || PKG_CONFIG_LIBDIR=/nonexistent meson setup "$WORK/gl-build" "$MESA" \
    "${COMMON[@]}" -Dgallium-drivers=zink -Dvulkan-drivers= -Degl=enabled -Degl-native-platform=surfaceless \
    -Dopengl=true -Dgles1=disabled -Dgles2=enabled
[ -f "$WORK/turnip-build/build.ninja" ] || PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" meson setup \
    "$WORK/turnip-build" "$MESA" "${COMMON[@]}" -Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm \
    -Dgallium-drivers= -Degl=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled
ninja -C "$WORK/gl-build"
ninja -C "$WORK/turnip-build" src/freedreno/vulkan/libvulkan_freedreno.dylib

# ---- out: everything next to each other, found through @loader_path only ----
OUT="$WORK/out"
rm -rf "$OUT"
mkdir -p "$OUT"
cp "$WORK/gl-build/src/egl/libEGL.1.dylib" "$WORK"/gl-build/src/gallium/targets/dri/libgallium-*.dylib \
    "$WORK/turnip-build/src/freedreno/vulkan/libvulkan_freedreno.dylib" "$PREFIX/lib/libdrm.dylib" "$OUT/"
ln -s libEGL.1.dylib "$OUT/libEGL.dylib"
clang "${CFLAGS[@]}" -dynamiclib -install_name @rpath/libvulkan.1.dylib -fvisibility=hidden \
    -I "$MESA/include" "$HERE/vk_shim.c" -o "$OUT/libvulkan.1.dylib"
for lib in "$OUT"/*.dylib; do
    [ -L "$lib" ] && continue
    for rp in $(otool -l "$lib" | awk '/LC_RPATH/{f=1} f&&/ path /{print $2; f=0}'); do
        install_name_tool -delete_rpath "$rp" "$lib"
    done
    install_name_tool -add_rpath @loader_path "$lib"
    codesign -s - -f "$lib" > /dev/null 2>&1
done
T="$HERE/test"
clang "${CFLAGS[@]}" "$T/glprobe.c" "$T/glapi.c" -framework OpenGL -o "$OUT/glprobe"
clang "${CFLAGS[@]}" -fobjc-arc "$T/glwindow.m" "$T/glapi.c" -framework OpenGL -framework Cocoa \
    -framework QuartzCore -framework IOSurface -o "$OUT/glwindow"
echo "built: $OUT"

[ $HOST_TEST = 1 ] || exit 0
# ---- host test: the same libraries over Lavapipe; the window test needs a logged-in session ----
printf "[binaries]\nllvm-config = '%s'\n" "${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}" > "$WORK/llvm.ini"
[ -f "$WORK/lvp-build/build.ninja" ] || meson setup "$WORK/lvp-build" "$MESA" --native-file "$WORK/llvm.ini" \
    -Dbuildtype=release -Dplatforms=macos -Dvulkan-drivers=swrast -Dgallium-drivers=llvmpipe -Dllvm=enabled \
    -Dshared-llvm=enabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled \
    -Dgles2=disabled -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dspirv-tools=disabled -Dshader-cache=disabled
ninja -C "$WORK/lvp-build" src/gallium/targets/lavapipe/libvulkan_lvp.dylib
export MALUM_GL_ICD="$WORK/lvp-build/src/gallium/targets/lavapipe/libvulkan_lvp.dylib"
export LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=zink
"$OUT/glprobe" cgl
"$OUT/glprobe" egl "$OUT/libEGL.dylib"
"$OUT/glwindow" "$OUT/libEGL.dylib" --size 1280x720 --frames 240 --resize --expect-surfaces
MALUM_WSI_COPY=1 "$OUT/glwindow" "$OUT/libEGL.dylib" --size 1280x720 --frames 120
"$OUT/glwindow" "$OUT/libEGL.dylib" --size 643x361 --frames 120 --interval 0 --expect-surfaces
"$OUT/glwindow" "$OUT/libEGL.dylib" --size 640x360 --frames 100000 --seconds 4 --interval 0 --no-check
