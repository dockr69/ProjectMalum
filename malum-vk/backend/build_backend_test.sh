#!/bin/bash
# Builds the Vulkan back end with Lavapipe, and compares what it draws with Apple's Metal on this Mac (test/).
# Run malum-vk/turnip/build_air_compare.sh once before: it builds Lavapipe. Same environment variables.
# build_backend_test.sh [SCENE...]: only the scenes whose names begin like this
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="${MALUM_AIR_PROBE_WORK:-${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}/air-probe}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
PASSES="${MALUM_AIR_PASSES:-$REPO/build/graphics/out/obj/air2nir_passes.o}"
O="$WORK/backend"
mkdir -p "$O"
T="$REPO/malum-vk/turnip"
python3 -I "$T/link_lavapipe.py" "$WORK/build-lvp" "$O/backend_test" "$("$LLVM_CONFIG" --includedir)" \
    -DMF_GPU_VA64 -I "$REPO/malum-metal/compositor" -I "$HERE" -I "$T" -I "$REPO/malum-air2v3d/runtime" -I "$REPO/malum-metal/v3d" \
    $(ls "$HERE"/mvk_*.c | grep -v mvk_surface.c) "$HERE/test/surface_host.c" "$HERE/test/main.c" "$HERE/test/checks.c" "$HERE/test/checks_batch.c" "$HERE/test/checks_frame.c" "$HERE/test/checks_direct.c" "$HERE/test/checks_lasting.c" "$HERE/test/checks_flight.c" "$HERE/test/checks_screen.c" "$HERE/test/checks_stays.c" "$HERE/test/checks_ycc.c" "$HERE/test/scenes.c" "$HERE/test/metal.m" \
    "$T/air_vk.c" "$T/air_vk_compute.c" "$T/air_vk_options_lvp.c" "$REPO/malum-air2v3d/runtime/air2nir.c" "$PASSES"
R="$REPO/malum-air2v3d/runtime"
SHADERS="$HERE/test/shaders.metal:$R/mfcs_copy_bytes.metal:$R/mfcs_fill_buffer.metal:$R/mfcs_mip.metal"
pids=() rc=0
for i in 0 1 2 3 4 5 6 7; do
    "$O/backend_test" "$SHADERS" ${VERBOSE:+-v} -p $i/8 "$@" > "$O/$i.log" 2>&1 &
    pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" || rc=1; done
cat "$O"/?.log
# once more with the passes queued and batched (mvk_batch.c)
for i in 0 1 2 3 4 5 6 7; do
    "$O/backend_test" "$SHADERS" -b -p $i/8 "$@" > "$O/batch-$i.log" 2>&1 &
    pids[$i]=$!
done
for p in "${pids[@]}"; do wait "$p" || rc=1; done
echo "batched:"
cat "$O"/batch-?.log
exit $rc
