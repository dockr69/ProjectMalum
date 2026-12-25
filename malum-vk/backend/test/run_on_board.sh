#!/bin/bash
# The scenes of build_backend_test.sh on a real A690: Metal's results are recorded on this Mac, and the board compares.
# run_on_board.sh COMMAND [SCENE...]: COMMAND runs its argument in a shell on the board, with our standard input
# (such as an ssh wrapper). Needs a plug-in build by build_malum_metal.py --gpu vulkan, for its objects.
set -euo pipefail
BOARD="$1"
shift
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
WORK="${MALUM_AIR_PROBE_WORK:-${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}/air-probe}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
G="$REPO/build/graphics" B="$REPO/malum-vk/backend" T="$REPO/malum-vk/turnip" R="$REPO/malum-air2v3d/runtime"
M="$WORK/mesa" O="$WORK/board"
mkdir -p "$O"
INC=(-DMF_GPU_VA64 -I "$REPO/malum-metal/compositor" -I "$B" -I "$T" -I "$REPO/malum-vk" -I "$R" -I "$REPO/malum-metal/v3d")
clang -w -fobjc-arc -Dmetal_open=real_open -Dmetal_bitcode=real_bitcode -Dmetal_run=real_run "${INC[@]}" \
    -c "$HERE/metal.m" -o "$O/metal.o"
python3 -I "$T/link_lavapipe.py" "$WORK/build-lvp" "$O/record" "$("$LLVM_CONFIG" --includedir)" -DRECORD "${INC[@]}" \
    $(ls "$B"/mvk_*.c | grep -v mvk_surface.c) "$HERE"/{surface_host,main,checks,checks_batch,checks_frame,checks_direct,checks_lasting,checks_flight,checks_screen,checks_stays,checks_ycc,scenes,recording}.c "$O/metal.o" \
    "$T/air_vk.c" "$T/air_vk_compute.c" "$T/air_vk_options_lvp.c" "$R/air2nir.c" "$G/out/obj/air2nir_passes.o"
SHADERS="$HERE/shaders.metal:$R/mfcs_copy_bytes.metal:$R/mfcs_fill_buffer.metal:$R/mfcs_mip.metal"
MALUM_RECORDING="$O/recording" "$O/record" "$SHADERS" "$@" | tail -1

ARGS=()
while IFS= read -r a; do
    [ "$a" = -force_load ] && { read -r a; ARGS+=("-Wl,-force_load,$a"); continue; }
    ARGS+=("$a")
done < "$G/MalumV3DMetal/vulkan/link.args"
# Mesa's own flags, so that its structs have the same layout here
while IFS= read -r a; do INC+=("$a"); done < <(python3 -I - "$WORK/build" <<'PY'
import json, os, shlex, sys
b = sys.argv[1]
c = next(c for c in json.load(open(b + "/compile_commands.json")) if c["file"].endswith("ir3/ir3_compiler.c"))
for a in shlex.split(c["command"]):
    if a.startswith("-D"): print(a)
    elif a.startswith("-I"): print("-I" + os.path.normpath(os.path.join(b, a[2:])))
PY
)
for d in src/compiler/nir src/vulkan/util src/util include; do INC+=(-I "$M/$d" -I "$WORK/build/$d"); done
for f in main checks checks_batch checks_frame checks_direct checks_lasting checks_flight checks_screen checks_stays checks_ycc scenes recording surface_board; do
    clang -c -O1 -w -std=gnu11 "${INC[@]}" "$HERE/$f.c" -o "$O/$f.o"
done
clang++ -w -Wl,-dead_strip,-undefined,dynamic_lookup "$O"/{main,checks,checks_batch,checks_frame,checks_direct,checks_lasting,checks_flight,checks_screen,checks_stays,checks_ycc,scenes,recording,surface_board}.o "${ARGS[@]}" \
    -L"$("$LLVM_CONFIG" --libdir)" $(cat "$G/out/llvm-static.libs") -lexpat -lz -framework IOKit -framework IOSurface \
    -framework CoreFoundation -o "$O/backend_board"
codesign -s - -f "$O/backend_board" 2> /dev/null
tar -czf - -C "$O" backend_board recording | $BOARD "mkdir -p /var/root/gpu && cd /var/root/gpu && tar -xzf - && ./backend_board recording $* 2>&1"
