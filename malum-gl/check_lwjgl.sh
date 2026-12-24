#!/bin/bash
# Loads the LWJGL (and SDL3) a game release ships, unchanged, on Malum's Vulkan libraries: test/LwjglCheck.java.
# The libraries are LWJGL's public jars as the release lists them; nothing of the game is downloaded.
#
#   check_lwjgl.sh <work directory outside the repository> [directory with the built libraries]
# Environment: JAVA_HOME (a JDK, default Homebrew's openjdk@21), LWJGL (version, default Minecraft 26.4.1's).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -ge 1 ] || { echo "usage: check_lwjgl.sh <work directory> [library directory]" >&2; exit 2; }
WORK="$1"
OUT="$(cd "${2:-$HERE/../build/gl/out}" && pwd)"
LWJGL="${LWJGL:-3.4.3-mojang}"
JDK="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}"
mkdir -p "$WORK/libs" "$WORK/classes" "$WORK/natives"
CP="$WORK/classes"
for module in lwjgl lwjgl-sdl lwjgl-vulkan; do
    for kind in "" -natives-macos-arm64; do
        jar="$module-$LWJGL$kind.jar"
        if [ ! -f "$WORK/libs/$jar" ]; then
            url="https://libraries.minecraft.net/org/lwjgl/$module/$LWJGL/$jar"
            curl -fsS -o "$WORK/libs/$jar.part" "$url"
            # the server's checksum of the file
            [ "$(curl -fsS "$url.sha1")" = "$(shasum "$WORK/libs/$jar.part" | cut -d' ' -f1)" ]
            mv "$WORK/libs/$jar.part" "$WORK/libs/$jar"
        fi
        CP="$CP:$WORK/libs/$jar"
    done
done
"$JDK/bin/javac" -d "$WORK/classes" -cp "$CP" "$HERE/test/LwjglCheck.java"
SDL_VULKAN_LIBRARY="$OUT/libvulkan.1.dylib" MALUM_WSI_LOG=1 "$JDK/bin/java" -XstartOnFirstThread \
    --enable-native-access=ALL-UNNAMED -Dorg.lwjgl.system.SharedLibraryExtractPath="$WORK/natives" \
    -Dorg.lwjgl.vulkan.libname="$OUT/libvulkan.1.dylib" -cp "$CP" LwjglCheck
