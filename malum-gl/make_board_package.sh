#!/bin/bash
# The board package for running the game: an arm64 Java 25, Malum's Vulkan libraries, the Java wrapper a launcher is
# given, a self-test and the two benchmarks. No game files, no account data, nothing that logs anybody in.
#
#   make_board_package.sh <work directory outside the repository> [directory with the built libraries]
# Environment: JAVA_HOME (a JDK for javac, default Homebrew's openjdk@21), MESA_INCLUDE (Vulkan headers).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -ge 1 ] || { echo "usage: make_board_package.sh <work directory> [library directory]" >&2; exit 2; }
mkdir -p "$1"
WORK="$(cd "$1" && pwd)"
OUT="$(cd "${2:-$HERE/../build/gl/out}" && pwd)"
JDK="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}"

# Eclipse Temurin, the free OpenJDK build of the Adoptium project; the checksum is the one its API publishes
JRE_NAME=OpenJDK25U-jre_aarch64_mac_hotspot_25.0.5.1_2.tar.gz
JRE_URL="https://github.com/adoptium/temurin25-binaries/releases/download/jdk-25.0.5.1%2B2/$JRE_NAME"
JRE_SHA256=70adbb3ce5cf924c8b60dd84272fdd5fba6d021014aa0c1f5cf66a198bd270c5
LWJGL=3.4.3-mojang

fetch() { # file, url
    [ -f "$1" ] || { curl -fsSL -o "$1.part" "$2" && mv "$1.part" "$1"; }
}
mkdir -p "$WORK/downloads" "$WORK/classpath" "$WORK/classes"
fetch "$WORK/downloads/$JRE_NAME" "$JRE_URL"
echo "$JRE_SHA256  $WORK/downloads/$JRE_NAME" | shasum -a 256 -c - >/dev/null

PACKAGE="$WORK/malum-mc"
rm -rf "$PACKAGE"
mkdir -p "$PACKAGE/bin" "$PACKAGE/lib" "$PACKAGE/jre" "$PACKAGE/selftest" "$PACKAGE/tools"
tar -xzf "$WORK/downloads/$JRE_NAME" -C "$PACKAGE/jre" --strip-components 1
for lib in libvulkan.1.dylib libvulkan_freedreno.dylib libdrm.dylib; do cp "$OUT/$lib" "$PACKAGE/lib/"; done
cp "$HERE/board-package/java" "$PACKAGE/bin/java"
cp "$HERE/board-package/selftest.sh" "$PACKAGE/selftest.sh"
chmod +x "$PACKAGE/bin/java" "$PACKAGE/selftest.sh"

# the self-test is compiled against LWJGL's public jars, which stay outside the package
CP="$WORK/classes"
for module in lwjgl lwjgl-sdl lwjgl-vulkan; do
    jar="$module-$LWJGL.jar"
    url="https://libraries.minecraft.net/org/lwjgl/$module/$LWJGL/$jar"
    fetch "$WORK/classpath/$jar" "$url"
    [ "$(curl -fsS "$url.sha1")" = "$(shasum "$WORK/classpath/$jar" | cut -d' ' -f1)" ]
    CP="$CP:$WORK/classpath/$jar"
done
"$JDK/bin/javac" --release 21 -d "$PACKAGE/selftest" -cp "$CP" "$HERE/test/LwjglCheck.java" \
    "$HERE/board-package/HelloJit.java"

BENCH="$HERE/../malum-vk/bench"
sh "$BENCH/build_mc_bench.sh" "$PACKAGE/tools/mc_bench"
sh "$BENCH/build_gpu_bench.sh" "$PACKAGE/tools/gpu_bench" >/dev/null 2>&1

tar -C "$WORK" -czf "$WORK/malum-mc.tar.gz" malum-mc
shasum -a 256 "$WORK/malum-mc.tar.gz"
du -sh "$PACKAGE"
