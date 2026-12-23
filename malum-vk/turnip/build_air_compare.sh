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
# Our sources with the flags Mesa compiled lvp_device.c with, then Mesa's own link line with our objects in front
python3 -I - "$B" "$HERE" "$REPO" "$O" "$T" "$("$LLVM_CONFIG" --includedir)" <<'PY'
import json, shlex, subprocess, sys
b, here, repo, o, target, llvm = sys.argv[1:]
cc = next(c for c in json.load(open(b + "/compile_commands.json")) if c["file"].endswith("lavapipe/lvp_device.c"))
a = shlex.split(cc["command"])
drop = set()
for f in ("-o", "-c", "-MF", "-MQ"):
    if f in a: drop |= {a.index(f), a.index(f) + 1}
a = [x for i, x in enumerate(a) if i not in drop and x != "-MD"]
a += ["-w", "-I" + repo + "/malum-air2v3d/runtime", "-I" + repo + "/malum-metal/v3d", "-I" + llvm, "-I" + b + "/../mesa/src/compiler/nir",
      "-I" + b + "/src/compiler/nir"]
objs = []
for src in (here + "/air_compare.c", here + "/air_compare_vk.c", here + "/air_compare_compute.c", here + "/air_vk.c", here + "/air_vk_compute.c", here + "/air_vk_options_lvp.c", repo + "/malum-air2v3d/runtime/air2nir.c"):
    objs.append(o + "/" + src.rsplit("/", 1)[1] + ".o")
    subprocess.run(a + ["-c", src, "-o", objs[-1]], cwd=cc["directory"], check=True)
objs.append(o + "/metal.o")
subprocess.run(["clang", "-fobjc-arc", "-O1", "-c", here + "/air_compare_metal.m", "-o", objs[-1]], check=True)
line = subprocess.run(["ninja", "-C", b, "-t", "commands", target], check=True, capture_output=True, text=True).stdout.splitlines()
l = shlex.split(next(x for x in reversed(line) if "-o " + target + " " in x))
l = [x for x in l if x != "-shared" and not x.startswith("-Wl,-install_name")]
l[l.index("-o") + 1] = o + "/air_compare"
l[1:1] = objs + [repo + "/build/graphics/out/obj/air2nir_passes.o", "-w"]
subprocess.run(l + ["-framework", "Metal", "-framework", "Foundation", "-lc++"], cwd=b, check=True)
PY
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
