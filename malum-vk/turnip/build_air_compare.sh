#!/bin/bash
# Builds Mesa's Lavapipe from the tree build_air_probe.sh prepared, links it with the plug-in's AIR translator and
# compares SkyLight's and QuartzCore's fragment functions with Apple's Metal on this Mac (air_compare.c).
# Run build_air_probe.sh first. Same environment variables.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
TURNIP="${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}"
WORK="${MALUM_AIR_PROBE_WORK:-$TURNIP/air-probe}"
MESON="${MESON:-meson}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
M="$WORK/mesa"
B="$WORK/build-lvp"
O="$WORK/compare"
[ -d /opt/homebrew/opt/bison/bin ] && export PATH="/opt/homebrew/opt/bison/bin:$PATH"
mkdir -p "$O"
if [ ! -f "$B/build.ninja" ]; then
    printf "[binaries]\nllvm-config = '%s'\n" "$LLVM_CONFIG" > "$O/llvm.ini"
    "$MESON" setup "$B" "$M" --native-file "$O/llvm.ini" -Dbuildtype=release -Dvulkan-drivers=swrast \
        -Dgallium-drivers=llvmpipe -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false \
        -Dgles1=disabled -Dgles2=disabled -Dllvm=enabled -Dshared-llvm=enabled -Dvideo-codecs= -Dzstd=disabled \
        -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dspirv-tools=disabled -Dshader-cache=disabled \
        > "$O/setup.log"
fi
T=src/gallium/targets/lavapipe/libvulkan_lvp.dylib
ninja -C "$B" "$T" > "$O/ninja.log" || { tail -20 "$O/ninja.log"; exit 1; }
python3 -I "$HERE/link_lavapipe.py" "$B" "$O/air_compare" "$("$LLVM_CONFIG" --includedir)" \
    -I "$HERE" -I "$REPO/malum-air2v3d/runtime" -I "$REPO/malum-metal/v3d" \
    "$HERE"/air_compare{,_vk,_compute}.c "$HERE/air_compare_metal.m" "$HERE"/air_vk{,_compute,_options_lvp}.c \
    "$REPO/malum-air2v3d/runtime/air2nir.c" "${MALUM_AIR_PASSES:-$REPO/build/graphics/out/obj/air2nir_passes.o}"
# Eight processes per library: Lavapipe compiles every shader for the CPU first
compare() { # LIBRARY AIRDIR
    local pids=() bad=0
    for i in 0 1 2 3 4 5 6 7; do
        "$O/air_compare" $STORAGE -p $i/8 "$1" "$2" > "$O/$(basename "$2").$i.log" 2>&1 &
        pids+=($!)
    done
    for p in "${pids[@]}"; do wait "$p" || bad=1; done
    cat "$O/$(basename "$2")".?.log
    return $bad
}
S=/System/Library
rc=0
for STORAGE in "" -s; do # once with uniform buffers, once with storage buffers
compare "$S/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib" "$WORK/air/skylight" || rc=1
compare "$S/Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib" "$WORK/air/quartzcore" || rc=1
done
exit $rc
