#!/bin/bash
# Builds Turnip (Mesa's Vulkan driver for Adreno) for macOS on the Malum A690 accelerator:
#   libdrm.dylib            the libdrm subset (malum-vk/libdrm_malum.c) over IOKit, or over the host fakes (--fake)
#   libvulkan_freedreno.dylib  Turnip from the Mesa pin with patches 0001, 0003, 0004 and 0005
#   malum_icd.json, turnip_smoke, turnip_surface   ICD manifest, the smoke test and the IOSurface test (load the ICD directly, no Vulkan loader needed)
#
# Usage: build_turnip_macos.sh [--fake]     (--fake: host build against the fake CP, then runs both tests)
# Environment: MESA_PIN (git checkout containing the pinned commit, default ~/Downloads/mesa-pin),
#   MALUM_TURNIP_WORK (default ~/Downloads/malum-turnip), MESON (default: meson on PATH).
# Needs: meson with mako, ninja, bison >= 3 (Homebrew's), glslangValidator, Apple clang.
set -euo pipefail

FAKE=0
[ "${1:-}" = "--fake" ] && FAKE=1
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
VK="$REPO/malum-vk"
MESA_PIN="${MESA_PIN:-$HOME/Downloads/mesa-pin}"
MESA_COMMIT=8deb2050a6269f166f66db934d8d6bb0ff1f6c37
WORK="${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}"
MESON="${MESON:-meson}"
LIBDRM=libdrm-2.4.124
LIBDRM_SHA256=ac36293f61ca4aafaf4b16a2a7afff312aa4f5c37c9fbd797de9e3c0863ca379
[ -d /opt/homebrew/opt/bison/bin ] && export PATH="/opt/homebrew/opt/bison/bin:$PATH"

mkdir -p "$WORK"

# ---- libdrm headers (MIT): only the headers are used, the library is ours ----
if [ ! -d "$WORK/$LIBDRM" ]; then
    curl -fsSL -o "$WORK/$LIBDRM.tar.xz" "https://dri.freedesktop.org/libdrm/$LIBDRM.tar.xz"
    echo "$LIBDRM_SHA256  $WORK/$LIBDRM.tar.xz" | shasum -a 256 -c -
    tar -xf "$WORK/$LIBDRM.tar.xz" -C "$WORK"
fi
PREFIX="$WORK/prefix"
mkdir -p "$PREFIX/include/libdrm" "$PREFIX/lib/pkgconfig"
cp "$WORK/$LIBDRM"/include/drm/*.h "$PREFIX/include/libdrm/"
cp "$WORK/$LIBDRM/xf86drm.h" "$WORK/$LIBDRM/xf86drmMode.h" "$PREFIX/include/"
cat > "$PREFIX/lib/pkgconfig/libdrm.pc" <<EOF
prefix=$PREFIX
includedir=\${prefix}/include
libdir=\${prefix}/lib
Name: libdrm
Description: libdrm subset over the Malum A690 accelerator (malum-vk/libdrm_malum.c)
Version: 2.4.124
Libs: -L\${libdir} -ldrm
Cflags: -I\${includedir} -I\${includedir}/libdrm
EOF
CFLAGS=(-std=c11 -arch arm64 -O2 -Wall -Wextra -Werror -I "$PREFIX/include" -I "$PREFIX/include/libdrm" -I "$VK")
# the IOKit library is what Turnip links against (and what the board runs)
clang "${CFLAGS[@]}" -dynamiclib -install_name @rpath/libdrm.dylib "$VK/libdrm_malum.c" "$VK/malum_msm.c" \
    "$VK/malum_msm_iokit.c" -framework IOKit -o "$PREFIX/lib/libdrm.dylib"

# ---- Turnip ----
MESA="$WORK/mesa"
if [ ! -d "$MESA" ]; then
    git -C "$MESA_PIN" worktree add --detach "$MESA" "$MESA_COMMIT"
    git -C "$MESA" apply "$HERE/0001-turnip-on-malum-macos.patch"
fi
# also into a tree an older version of this script made
grep -q drmMalumBoSize "$MESA/src/freedreno/vulkan/tu_knl_drm_msm.cc" ||
    patch -s -d "$MESA" -p1 < "$HERE/0003-turnip-import-iosurfaces.patch"
grep -q "starting over for each deleted block" "$MESA/src/freedreno/ir3/ir3_legalize.c" ||
    patch -s -d "$MESA" -p1 < "$HERE/0004-ir3-jumps-in-one-pass.patch"
grep -q "What is never a number" "$MESA/src/compiler/nir/nir_search_helpers.h" ||
    patch -s -d "$MESA" -p1 < "$REPO/malum-metal/mesa/patches/nan-clamp.patch"
    patch -s -d "$MESA" -p1 < "$HERE/0005-turnip-no-sync-payload-copy.patch"
BUILD="$WORK/build"
if [ ! -f "$BUILD/build.ninja" ]; then
    PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" "$MESON" setup "$BUILD" "$MESA" -Dbuildtype=release \
        -Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm -Dgallium-drivers= -Dplatforms= -Dglx=disabled \
        -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled \
        -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled \
        -Dspirv-tools=disabled -Dshader-cache=disabled
fi
ninja -C "$BUILD" src/freedreno/vulkan/libvulkan_freedreno.dylib

OUT="$WORK/out"
[ $FAKE = 1 ] && OUT="$WORK/out-fake"
mkdir -p "$OUT"
cp "$BUILD/src/freedreno/vulkan/libvulkan_freedreno.dylib" "$OUT/"
# only @loader_path: the build prefix meson records would pick its libdrm over the one next to the driver
for rp in $(otool -l "$OUT/libvulkan_freedreno.dylib" | awk '/LC_RPATH/{f=1} f&&/ path /{print $2; f=0}'); do
    install_name_tool -delete_rpath "$rp" "$OUT/libvulkan_freedreno.dylib"
done
install_name_tool -add_rpath @loader_path "$OUT/libvulkan_freedreno.dylib"
if [ $FAKE = 1 ]; then
    # libdrm over the real service/queue/ring code on the fake CP (tests/turnip_fake_backend.cpp)
    K="$REPO/malum-kext"
    clang "${CFLAGS[@]}" -c "$VK/libdrm_malum.c" -o "$WORK/libdrm_malum.o"
    clang "${CFLAGS[@]}" -c "$VK/malum_msm.c" -o "$WORK/malum_msm.o"
    clang++ -std=c++20 -arch arm64 -O1 -Wall -Wextra -Werror -dynamiclib -install_name @rpath/libdrm.dylib \
        -I "$K" -I "$REPO/tests" -I "$VK" "$REPO/tests/turnip_fake_backend.cpp" "$WORK/libdrm_malum.o" \
        "$WORK/malum_msm.o" "$K/gpu_a690_uc.cpp" "$K/gpu_a690_service.cpp" "$K/gpu_a690_queue.cpp" \
        "$K/gpu_a690_vm.cpp" "$K/gpu_smmu.cpp" "$K/gpu_ring.cpp" -framework IOSurface -framework CoreFoundation \
        -o "$OUT/libdrm.dylib"
else
    cp "$PREFIX/lib/libdrm.dylib" "$OUT/"
fi
clang -std=c11 -arch arm64 -O2 -Wall -Wextra -Werror -I "$MESA/include" "$REPO/tests/turnip_smoke.c" \
    -o "$OUT/turnip_smoke"
clang -std=c11 -arch arm64 -O2 -Wall -Wextra -Werror -Wno-four-char-constants -I "$MESA/include" \
    "$REPO/tests/turnip_surface.c" -framework IOSurface -framework CoreFoundation -o "$OUT/turnip_surface"
cat > "$OUT/malum_icd.json" <<'EOF'
{
    "file_format_version": "1.0.1",
    "ICD": {
        "library_path": "./libvulkan_freedreno.dylib",
        "api_version": "1.4.0",
        "is_portability_driver": false
    }
}
EOF
codesign -s - -f "$OUT/libvulkan_freedreno.dylib" "$OUT/libdrm.dylib" "$OUT/turnip_smoke" \
    "$OUT/turnip_surface" >/dev/null 2>&1
echo "built: $OUT"
if [ $FAKE = 1 ]; then
    MALUM_FAKE_REPORT=1 "$OUT/turnip_smoke" "$OUT/libvulkan_freedreno.dylib" --no-gpu
    "$OUT/turnip_surface" "$OUT/libvulkan_freedreno.dylib" --no-gpu
fi
