#!/bin/sh
# gpu_bench for the board (arm64 macOS): build_gpu_bench.sh OUT. MESA_INCLUDE: any tree with vulkan/vulkan.h.
# Under Linux on the same board: cc -O2 -std=gnu11 gpu_bench.c -ldl -o gpu_bench && ./gpu_bench libvulkan.so.1
# The *.spv.inc are made by glslangValidator -V --target-env vulkan1.3 --vn NAME_STAGE_spv from the shaders.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
MESA_INCLUDE="${MESA_INCLUDE:-${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}/air-probe/mesa/include}"
clang -std=gnu11 -arch arm64 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -I "$MESA_INCLUDE" "$HERE/gpu_bench.c" -o "$1"
codesign -s - -f "$1"
