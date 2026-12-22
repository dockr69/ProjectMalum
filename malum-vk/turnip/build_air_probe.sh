#!/bin/bash
# Task D2: builds Turnip from the Metal plug-in's own Mesa (26.3.2, not the pin build_turnip_macos.sh uses), links it
# with the plug-in's AIR translator into air_probe.c and runs that against the fake GPU. Host only.
#
# Needs: ./build.sh graphics' output (build/graphics), build_turnip_macos.sh --fake run once (libdrm headers and the
# fake libdrm), Homebrew's LLVM, and what build_turnip_macos.sh needs.
# Environment: MALUM_TURNIP_WORK as there; MALUM_AIR_PROBE_WORK (default $MALUM_TURNIP_WORK/air-probe); MESON.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
TURNIP="${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}"
WORK="${MALUM_AIR_PROBE_WORK:-$TURNIP/air-probe}"
MESON="${MESON:-meson}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
G="$REPO/build/graphics"
M="$WORK/mesa"
B="$WORK/build"
[ -d /opt/homebrew/opt/bison/bin ] && export PATH="/opt/homebrew/opt/bison/bin:$PATH"

mkdir -p "$WORK"
if [ ! -d "$M" ]; then
    rm -rf "$M.tmp"
    cp -R "$G/mesa" "$M.tmp"
    for p in 0001-turnip-on-malum-macos.patch 0002-turnip-mesa-26.3.2-macos.patch; do
        patch -s -d "$M.tmp" -p1 < "$HERE/$p"
    done
    mv "$M.tmp" "$M"
fi
# also into a tree an older version of this script made
grep -q drmMalumBoSize "$M/src/freedreno/vulkan/tu_knl_drm_msm.cc" ||
    patch -s -d "$M" -p1 < "$HERE/0003-turnip-import-iosurfaces.patch"
if [ ! -f "$B/build.ninja" ]; then
    PKG_CONFIG_PATH="$TURNIP/prefix/lib/pkgconfig" "$MESON" setup "$B" "$M" -Dbuildtype=release \
        -Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm -Dgallium-drivers= -Dplatforms= -Dglx=disabled \
        -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled \
        -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled \
        -Dspirv-tools=disabled -Dshader-cache=disabled > "$WORK/setup.log"
fi
ninja -C "$B" src/freedreno/vulkan/libvulkan_freedreno.dylib > "$WORK/ninja.log" ||
    { tail -20 "$WORK/ninja.log"; exit 1; }

# Mesa's own flags for ir3, so that struct layouts match
FLAGS=()
while IFS= read -r l; do FLAGS+=("$l"); done < <(python3 -I - "$B" <<'PY'
import json, os, shlex, sys
b = sys.argv[1]
for c in json.load(open(b + "/compile_commands.json")):
    if c["file"].endswith("ir3/ir3_compiler.c"):
        for a in shlex.split(c["command"]):
            if a.startswith("-D"): print(a)
            elif a.startswith("-I"): print("-I" + os.path.normpath(os.path.join(b, a[2:])))
        break
PY
)
for d in compiler/nir vulkan/util freedreno freedreno/common; do FLAGS+=(-I"$M/src/$d" -I"$B/src/$d"); done
CC=(clang -arch arm64 -O2 -std=gnu11 -w -I"$REPO/malum-air2v3d/runtime" -I"$REPO/malum-metal/v3d" "${FLAGS[@]}")
"${CC[@]}" -c "$HERE/air_probe.c" -o "$WORK/air_probe.o"
"${CC[@]}" -I"$("$LLVM_CONFIG" --includedir)" -c "$REPO/malum-air2v3d/runtime/air2nir.c" -o "$WORK/air2nir.o"

LIBS=()
for l in runtime/libvulkan_lite_runtime runtime/libvulkan_runtime runtime/libvulkan_instance wsi/libvulkan_wsi; do
    LIBS+=("-Wl,-force_load,$B/src/vulkan/$l.a")
done
for l in freedreno/ir3/libfreedreno_ir3 freedreno/isa/libir3encode freedreno/isa/libir3decode \
    freedreno/common/libfreedreno_common freedreno/fdl/libfreedreno_layout \
    freedreno/perfcntrs/libfreedreno_perfcntrs compiler/nir/libnir compiler/spirv/libvtn compiler/libcompiler \
    compiler/isaspec/libisaspec vulkan/util/libvulkan_util util/libxmlconfig util/libmesa_util \
    util/libmesa_util_simd util/blake3/libblake3 c11/impl/libmesa_util_c11; do
    LIBS+=("$B/src/$l.a")
done
read -ra LLVM <<< "$("$LLVM_CONFIG" --ldflags) $(tr '\n' ' ' < "$G/out/llvm-static.libs")"
cp "$TURNIP/out-fake/libdrm.dylib" "$WORK/"
clang++ -arch arm64 -w -Wl,-dead_strip,-undefined,dynamic_lookup,-rpath,@executable_path "$WORK/air_probe.o" \
    "$WORK/air2nir.o" "$G/out/obj/air2nir_passes.o" "$B"/src/freedreno/vulkan/libvulkan_freedreno.dylib.p/*.o \
    "${LIBS[@]}" "${LLVM[@]}" "$WORK/libdrm.dylib" -lz -o "$WORK/air_probe"
"$WORK/air_probe"
