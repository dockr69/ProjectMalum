#!/bin/bash
# The Metal plug-in with the Q8B's device layer and the Vulkan back end on Lavapipe, driven through Metal's API on this
# Mac (test/plugin_test.m). Needs ./build.sh graphics' output and malum-vk/turnip/build_air_compare.sh run once.
# Same environment variables as malum-vk/backend/build_backend_test.sh.
# build_plugin_test.sh [--fake | --bundle] [TEST...]. --fake: with Turnip on the fake A690 of tests/turnip_fake_backend.cpp, which
# takes every job and draws nothing. --bundle: the finished bundle, which finds no A690 on this Mac and has to get by.
# Both need a build by build_malum_metal.py --gpu vulkan.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="${MALUM_AIR_PROBE_WORK:-${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}/air-probe}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
G="$REPO/build/graphics/out/obj"
PASSES="${MALUM_AIR_PASSES:-$G/air2nir_passes.o}"
O="$WORK/plugin"
mkdir -p "$O"
own() { clang -fobjc-arc -O1 -Wall -Wextra -Werror "$@"; }
if [ "${1:-}" = "--bundle" ]; then
    own -dynamiclib -DINTERPOSE "$HERE/test/service.c" -framework IOKit -o "$O/service.dylib"
    own "$HERE/test/plugin_test.m" -Wl,-undefined,dynamic_lookup -framework IOSurface -framework Metal \
        -framework Foundation -o "$O/plugin_test_bundle"
    MALUM_TEST_BUNDLE="${MALUM_OUT_DIR:-$REPO/build/malum-metal-vulkan}/MalumV3DMetal.bundle" \
        DYLD_INSERT_LIBRARIES="$O/service.dylib" exec "$O/plugin_test_bundle" "$HERE/test/plugin_test.metal" without
fi
if [ "${1:-}" = "--fake" ]; then
    shift
    L="$REPO/build/graphics/MalumV3DMetal" K="$REPO/malum-kext"
    ARGS=()
    while IFS= read -r a; do
        case "$a" in
        */malum_msm_iokit.o) ;; # the way to the real kernel service
        -force_load) ARGS+=("-Wl,-force_load") ;;
        *) [ "${ARGS[*]: -1}" = "-Wl,-force_load" ] && ARGS+=("-Wl,$a") || ARGS+=("$a") ;;
        esac
    done < "$L/vulkan/link.args"
    own -c "$HERE/test/plugin_test.m" -o "$O/plugin_test.o"
    own -c "$HERE/test/service.c" -o "$O/service.o"
    LLVM="$("$LLVM_CONFIG" --libdir)"
    # shellcheck disable=SC2046 # a list of libraries
    clang++ -std=c++20 -O1 -w -Wl,-dead_strip,-undefined,dynamic_lookup -I "$K" -I "$REPO/tests" \
        -I "$REPO/malum-vk" "$REPO/tests/turnip_fake_backend.cpp" "$K"/gpu_a690_{uc,service,queue,vm}.cpp \
        "$K/gpu_smmu.cpp" "$K/gpu_ring.cpp" "$O/plugin_test.o" "$O/service.o" "$L/device.arm64.o" "${ARGS[@]}" -L"$LLVM" \
        $(cat "$REPO/build/graphics/out/llvm-static.libs") -lexpat -lz -framework IOKit -framework IOSurface \
        -framework Metal -framework Foundation -o "$O/plugin_test_fake"
    MALUM_TEST_RUNS_ONLY=1 exec "$O/plugin_test_fake" "$HERE/test/plugin_test.metal" "$@"
fi
B="$REPO/malum-vk/backend" T="$REPO/malum-vk/turnip" R="$REPO/malum-air2v3d/runtime"
python3 "$REPO/malum-metal/build_malum_metal.py" --gpu vulkan --object "$O/plugin.o"
own -c "$HERE/test/plugin_test.m" -o "$O/plugin_test.o"
own -c "$HERE/test/service.c" -o "$O/service.o"
python3 -I "$T/link_lavapipe.py" "$WORK/build-lvp" "$O/plugin_test" "$("$LLVM_CONFIG" --includedir)" \
    -DMF_GPU_VA64 -I "$REPO/malum-metal/compositor" -I "$B" -I "$T" -I "$R" -I "$REPO/malum-metal/v3d" \
    "$O/plugin.o" "$O/plugin_test.o" "$O/service.o" $(ls "$B"/mvk_*.c | grep -v mvk_surface.c) "$B/test/surface_host.c" \
    "$T/air_vk.c" "$T/air_vk_compute.c" "$T/air_vk_options_lvp.c" "$R/air2nir.c" "$R/air_stitch.c" \
    "$R/air_reflect.c" "$PASSES"
"$O/plugin_test" "$HERE/test/plugin_test.metal" "$@"
