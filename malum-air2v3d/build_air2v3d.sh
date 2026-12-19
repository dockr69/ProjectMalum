#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
BUILD_TYPE="${BUILD_TYPE:-Release}"

cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" -G Ninja   -DCMAKE_C_COMPILER="${CC:-clang}"   -DCMAKE_CXX_COMPILER="${CXX:-clang++}"   -DCMAKE_BUILD_TYPE="$BUILD_TYPE"   ${MESA_SRC_DIR:+-DMESA_SRC_DIR="$MESA_SRC_DIR"}   ${MESA_BUILD_DIR:+-DMESA_BUILD_DIR="$MESA_BUILD_DIR"}

# nproc(1) is GNU/Linux; macOS only provides sysctl(8).
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
ninja -C "$BUILD_DIR" -j"$JOBS"
ctest --test-dir "$BUILD_DIR" --output-on-failure
