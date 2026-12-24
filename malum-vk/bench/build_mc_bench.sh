#!/bin/sh
# mc_bench for the board (arm64 macOS): build_mc_bench.sh OUT. MESA_INCLUDE: any tree with vulkan/vulkan.h.
# Under Linux on the same board (no window): cc -O2 -std=gnu11 mc_bench.c mc_gpu.c mc_world.c -lm -ldl -o mc_bench
# The *.spv.inc are made by glslangValidator -V --target-env vulkan1.3 --vn NAME_STAGE_spv from the shaders.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
MESA_INCLUDE="${MESA_INCLUDE:-${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}/air-probe/mesa/include}"
FLAGS="-arch arm64 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers"
OBJ="$(mktemp -d)"
trap 'rm -rf "$OBJ"' EXIT
clang $FLAGS -std=gnu11 -I "$MESA_INCLUDE" -c "$HERE/mc_bench.c" -o "$OBJ/bench.o"
clang $FLAGS -std=gnu11 -I "$MESA_INCLUDE" -c "$HERE/mc_gpu.c" -o "$OBJ/gpu.o"
clang $FLAGS -std=gnu11 -c "$HERE/mc_world.c" -o "$OBJ/world.o"
clang $FLAGS -fobjc-arc -c "$HERE/mc_window.m" -o "$OBJ/window.o"
clang -arch arm64 "$OBJ/bench.o" "$OBJ/gpu.o" "$OBJ/world.o" "$OBJ/window.o" -framework AppKit -framework QuartzCore -o "$1"
codesign -s - -f "$1" 2>/dev/null
