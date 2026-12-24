#!/bin/sh
# What has to work before the game can: selftest.sh [directory of a Minecraft installation or of the launcher]
# The Java, its compiler under ZGC, and, with the directory, the installation's LWJGL and SDL3 on Malum's Vulkan.
# Nothing of the installation is written, and only its libraries folder is read.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
JAVA="$HERE/bin/java"

echo "== Java"
"$JAVA" -version
echo "== compiled code under ZGC"
"$JAVA" -XX:+UseZGC -cp "$HERE/selftest" HelloJit

if [ $# -ge 1 ]; then
    echo "== LWJGL and SDL3 of the installation"
    # the newest LWJGL that has SDL3 bindings
    VERSION="$(find "$1" -type d -path '*/org/lwjgl/lwjgl-sdl/*' | sed 's|.*/||' | sort -V | tail -1)"
    [ -n "$VERSION" ] || { echo "no LWJGL with SDL3 under $1: has the game been started once by its launcher?"; exit 1; }
    CP="$HERE/selftest"
    for module in lwjgl lwjgl-sdl lwjgl-vulkan; do
        for kind in "" -natives-macos-arm64; do
            jar="$(find "$1" -type f -name "$module-$VERSION$kind.jar" | head -1)"
            [ -n "$jar" ] || { echo "no LWJGL with SDL3 complete under $1: $module-$VERSION$kind.jar is missing"; exit 1; }
            CP="$CP:$jar"
        done
    done
    "$JAVA" -XstartOnFirstThread --enable-native-access=ALL-UNNAMED \
        -Dorg.lwjgl.system.SharedLibraryExtractPath="${TMPDIR:-/tmp}/malum-selftest-natives" -cp "$CP" LwjglCheck
fi

if [ -x "$HERE/tools/mc_bench" ]; then
    echo "== the load shaped like the game, offscreen"
    "$HERE/tools/mc_bench" "$HERE/lib/libvulkan_freedreno.dylib" --load light --seconds 3
fi
echo "selftest done"
