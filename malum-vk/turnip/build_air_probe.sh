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
LLD="${LD64_LLD:-/opt/homebrew/opt/lld/bin/ld64.lld}" # the linker build_malum_metal.py uses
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
grep -q "starting over for each deleted block" "$M/src/freedreno/ir3/ir3_legalize.c" ||
    patch -s -d "$M" -p1 < "$HERE/0004-ir3-jumps-in-one-pass.patch"
grep -q "What is never a number" "$M/src/compiler/nir/nir_search_helpers.h" ||
    patch -s -d "$M" -p1 < "$REPO/malum-metal/mesa/patches/nan-clamp.patch"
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
for f in air_probe air_gfx_probe air_vk; do "${CC[@]}" -c "$HERE/$f.c" -o "$WORK/$f.o"; done
# air_vk_options.cc sees Turnip's private structs: the flags of Turnip's own tu_device.cc
python3 -I - "$B" "$HERE/air_vk_options.cc" "$WORK/air_vk_options.o" <<'PY'
import json, shlex, subprocess, sys
b, src, out = sys.argv[1:]
c = next(c for c in json.load(open(b + "/compile_commands.json")) if c["file"].endswith("vulkan/tu_device.cc"))
a = shlex.split(c["command"])
skip = {a.index("-o"), a.index("-o") + 1, a.index("-c"), a.index("-c") + 1}
for f in ("-MF", "-MQ"):
    if f in a: skip |= {a.index(f), a.index(f) + 1}
a = [x for i, x in enumerate(a) if i not in skip and x != "-MD"]
sys.exit(subprocess.call(a + ["-w", "-c", src, "-o", out], cwd=c["directory"]))
PY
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
link() {
    clang++ -arch arm64 -w -Wl,-dead_strip,-undefined,dynamic_lookup,-rpath,@executable_path "$@" \
        "$WORK/air_vk.o" "$WORK/air_vk_options.o" "$WORK/air2nir.o" "$G/out/obj/air2nir_passes.o" \
        "$B"/src/freedreno/vulkan/libvulkan_freedreno.dylib.p/*.o "${LIBS[@]}" "${LLVM[@]}" "$WORK/libdrm.dylib" -lz
}
link "$WORK/air_probe.o" -o "$WORK/air_probe"
link "$WORK/air_gfx_probe.o" -o "$WORK/air_gfx_probe"
# As a bundle, the way the plug-in would carry it: does the arm64e conversion of build_malum_metal.py take it?
link -bundle -fuse-ld="$LLD" -mmacosx-version-min=15.0 -Wl,-fixup_chains "$WORK/air_gfx_probe.o" "$G/out/obj/mfcs_zstd_stubs.o" -o "$WORK/turnip.bundle"
clang++ -std=c++20 "$REPO/malum-metal/packaging/slice.cpp" -o "$WORK/slice"
"$WORK/slice" "$WORK/turnip.bundle" "$WORK/turnip.arm64e.bundle"
echo "arm64e bundle: $(stat -f %z "$WORK/turnip.arm64e.bundle") bytes"
"$WORK/air_probe"
# This Mac's own shader libraries: read where they are, never copied into the repository
SHADERS=("$WORK"/air/skylight "$WORK"/air/quartzcore)
S=/System/Library
for i in 0 1; do
    [ -d "${SHADERS[$i]}" ] && continue
    lib=("$S/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib" \
        "$S/Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib")
    mkdir -p "${SHADERS[$i]}"
    python3 -I "$REPO/malum-metal/tools/metallib.py" extract-all "${lib[$i]}" "${SHADERS[$i]}" > /dev/null
done
"$WORK/air_gfx_probe" "${SHADERS[@]}"
