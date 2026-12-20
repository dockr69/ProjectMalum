#!/usr/bin/env bash
# Build the Mesa compiler libraries both air2v3d backends link (Broadcom V3D and Freedreno ir3) from one
# pinned commit, natively on a macOS host. NIR's ABI is not stable: the AIR frontend and both backends
# must come from the same tree.
#
#   MESA_SRC_DIR=~/Downloads/mesa-pin  MESON_VENV=~/Downloads/mesa-pin-venv  ./build_mesa_pin.sh
#
# Needs: git, ninja, Homebrew bison >= 3 (macOS ships 2.3), Homebrew LLVM (llvm-ar), and a venv with
# meson, mako, pyyaml and packaging (uv venv "$MESON_VENV" && VIRTUAL_ENV="$MESON_VENV" uv pip install meson
# mako pyyaml packaging). Then build air2v3d with MESA_SRC_DIR / MESA_BUILD_DIR="$MESA_SRC_DIR/build".
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
MESA_PIN=8deb2050a62
: "${MESA_SRC_DIR:=$HOME/Downloads/mesa-pin}" "${MESON_VENV:=$HOME/Downloads/mesa-pin-venv}"
export PATH="/opt/homebrew/opt/bison/bin:$MESON_VENV/bin:/opt/homebrew/opt/llvm/bin:$PATH"

if [ ! -d "$MESA_SRC_DIR/.git" ]; then
    git clone --filter=blob:none --no-checkout https://gitlab.freedesktop.org/mesa/mesa.git "$MESA_SRC_DIR"
fi
git -C "$MESA_SRC_DIR" checkout -q "$MESA_PIN"
[ "$(git -C "$MESA_SRC_DIR" rev-parse --short=11 HEAD)" = "$MESA_PIN" ] || { echo "Mesa is not at $MESA_PIN" >&2; exit 1; }

# The Broadcom common code includes xf86drm.h; Malum's drm-xnu provides it. Meson's c_args cannot carry a
# path with spaces (iCloud Drive), so a link without spaces points at it.
DRM="$MESA_SRC_DIR/.malum-drm-xnu"
ln -sfn "$HERE/../malum-metal/drm-xnu" "$DRM"
# opengl=true only makes Meson build the full NIR (with_gfx_compute); no GL library target is built.
OPTS=(-Dgallium-drivers=v3d -Dvulkan-drivers= -Dtools=freedreno -Dplatforms= -Dglx=disabled -Degl=disabled
      -Dgbm=disabled -Dopengl=true -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dvideo-codecs=
      -Dzstd=disabled -Dexpat=disabled -Dshader-cache=disabled -Dvalgrind=disabled -Dlibunwind=disabled
      -Dbuildtype=debugoptimized "-Dc_args=-I$DRM/include -I$DRM" "-Dcpp_args=-I$DRM/include -I$DRM")
if [ ! -f "$MESA_SRC_DIR/build/build.ninja" ]; then
    (cd "$MESA_SRC_DIR" && meson setup build "${OPTS[@]}")
else
    (cd "$MESA_SRC_DIR" && meson configure build "${OPTS[@]}")
fi

cd "$MESA_SRC_DIR/build"
LIBS=(src/compiler/nir/libnir.a src/compiler/libcompiler.a src/util/libmesa_util.a src/util/libmesa_util_simd.a
      src/c11/impl/libmesa_util_c11.a src/util/blake3/libblake3.a
      src/broadcom/compiler/libbroadcom_compiler.a src/broadcom/qpu/libbroadcom_qpu.a
      src/broadcom/libbroadcom_v3d.a src/broadcom/libbroadcom-v71.a src/broadcom/libbroadcom-v42.a
      src/broadcom/libv3d_neon.a src/broadcom/cle/libbroadcom_cle.a
      src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/common/libfreedreno_common.a
      src/freedreno/isa/libir3encode.a src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a src/freedreno/isa/ir3-disasm)
ninja "${LIBS[@]}"
[ "$(llvm-ar t src/compiler/nir/libnir.a | wc -l)" -gt 1 ] || { echo "libnir.a is only the stub" >&2; exit 1; }
echo "[mesa-pin] $MESA_PIN built in $MESA_SRC_DIR/build"
