#!/bin/bash
# What the Metal plug-in links on the Q8B in place of the V3D's libraries: Turnip from the plug-in's own Mesa, the
# Vulkan back end, the AIR translator, and libdrm over the A690's kernel service. build_malum_metal.py --gpu vulkan
# runs it. The last file it writes, OUT/link.args, has the linker's arguments, one a line.
#
# build_backend.sh OUT. Needs malum-vk/turnip/build_air_probe.sh run once, which builds Turnip; same environment.
set -euo pipefail
OUT="$1"
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
TURNIP="${MALUM_TURNIP_WORK:-$HOME/Downloads/malum-turnip}"
WORK="${MALUM_AIR_PROBE_WORK:-$TURNIP/air-probe}"
LLVM_CONFIG="${LLVM_CONFIG:-/opt/homebrew/opt/llvm/bin/llvm-config}"
M="$WORK/mesa" B="$WORK/build" G="$REPO/build/graphics/out"
VK="$REPO/malum-vk" R="$REPO/malum-air2v3d/runtime"
[ -f "$B/build.ninja" ] || { echo "no Turnip in $B: run malum-vk/turnip/build_air_probe.sh" >&2; exit 1; }
# a tree patched before 0003 existed builds as well, but takes no IOSurface: the desktop would stay on the CPU
grep -q drmMalumBoSize "$M/src/freedreno/vulkan/tu_knl_drm_msm.cc" ||
    { echo "$M lacks patch 0003: run malum-vk/turnip/build_air_probe.sh" >&2; exit 1; }
ninja -C "$B" src/freedreno/vulkan/libvulkan_freedreno.dylib > "$WORK/ninja.log" ||
    { tail -20 "$WORK/ninja.log" >&2; exit 1; }
mkdir -p "$OUT"
rm -f "$OUT"/*.o "$OUT/link.args"

# Mesa's own flags, so that its structs have the same layout here: ir3's for C, Turnip's for its private headers
python3 -I - "$B" "$M" "$OUT" "$("$LLVM_CONFIG" --includedir)" "$TURNIP/prefix/include" "$VK" "$R" "$REPO" <<'PY'
import glob
import json
import shlex
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

b, mesa, out, llvm, drm, vk, runtime, repo = sys.argv[1:]
commands = json.loads(Path(b, "compile_commands.json").read_text())


def flags(name):
    c = next(c for c in commands if c["file"].endswith(name))
    a, keep = shlex.split(c["command"]), []
    while a:
        x = a.pop(0)
        if x in ("-o", "-c", "-MF", "-MQ"):
            a.pop(0)
        elif x != "-MD":
            keep.append(x)
    return keep, c["directory"]


warn = ["-Wall", "-Wextra", "-Werror"]
target = ["-mmacosx-version-min=15.0"]
c, directory = flags("ir3/ir3_compiler.c")
for d in ("compiler/nir", "vulkan/util", "freedreno", "freedreno/common", "util"):
    c += [f"-I{mesa}/src/{d}", f"-I{b}/src/{d}"]
c += ["-w", "-DMF_GPU_VA64", f"-I{mesa}/include", f"-I{llvm}"]
c += [f"-I{d}" for d in (runtime, repo + "/malum-metal/v3d", repo + "/malum-metal/compositor", vk + "/backend",
                         vk + "/turnip", vk)]
cc = ["clang", "-std=c11", "-arch", "arm64", "-O2", *warn, f"-I{drm}", f"-I{drm}/libdrm", f"-I{vk}"]
cxx, _ = flags("vulkan/tu_device.cc")
jobs = [(cc, vk + f"/{f}.c") for f in ("libdrm_malum", "malum_msm", "malum_msm_iokit")]
jobs += [(c, f) for f in sorted(glob.glob(vk + "/backend/mvk_*.c"))]
jobs += [(c, vk + f"/turnip/{f}.c") for f in ("air_vk", "air_vk_compute")]
jobs += [(c, runtime + f"/{f}.c") for f in ("air2nir", "air_stitch", "air_reflect")]
jobs += [(cxx + ["-w"], vk + "/turnip/air_vk_options.cc")]


def build(job):
    how, source = job
    return subprocess.run([*how, *target, "-c", source, "-o", f"{out}/{Path(source).stem}.o"], cwd=directory).returncode


with ThreadPoolExecutor() as pool:
    sys.exit(any(pool.map(build, jobs)))
PY

{
    ls "$OUT"/*.o
    echo "$G/obj/air2nir_passes.o"
    echo "$G/obj/mfcs_zstd_stubs.o"
    ls "$B"/src/freedreno/vulkan/libvulkan_freedreno.dylib.p/*.o
    # their entry points are found by name only
    for l in runtime/libvulkan_lite_runtime runtime/libvulkan_runtime runtime/libvulkan_instance wsi/libvulkan_wsi; do
        printf '%s\n' -force_load "$B/src/vulkan/$l.a"
    done
    for l in freedreno/ir3/libfreedreno_ir3 freedreno/isa/libir3encode freedreno/isa/libir3decode \
        freedreno/common/libfreedreno_common freedreno/fdl/libfreedreno_layout \
        freedreno/perfcntrs/libfreedreno_perfcntrs compiler/nir/libnir compiler/spirv/libvtn compiler/libcompiler \
        compiler/isaspec/libisaspec vulkan/util/libvulkan_util util/libxmlconfig util/libmesa_util \
        util/libmesa_util_simd util/blake3/libblake3 c11/impl/libmesa_util_c11; do
        echo "$B/src/$l.a"
    done
} > "$OUT/link.args.new"
mv "$OUT/link.args.new" "$OUT/link.args"
