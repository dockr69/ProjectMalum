#!/bin/bash
# Frames as WindowServer draws them without a GPU, through two finished bundles on this Mac: the times of each, and
# whether the display had the same bytes after every frame (test/bench_windowserver.m).
# bench_windowserver.sh OLD.bundle NEW.bundle
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
O="$(cd "$HERE/../.." && pwd)/build/tests/windowserver"
mkdir -p "$O"
own() { clang -fobjc-arc -O2 -Wall -Wextra -Werror "$@"; }
own -dynamiclib -DINTERPOSE "$HERE/test/service.c" -framework IOKit -o "$O/service.dylib"
own "$HERE/test/bench_windowserver.m" -Wl,-undefined,dynamic_lookup -framework IOSurface -framework Metal \
    -framework Foundation -o "$O/bench_windowserver"
for cache in cached combined; do
    for which in old new; do
        [ $which = old ] && bundle="$1" || bundle="$2"
        DYLD_INSERT_LIBRARIES="$O/service.dylib" "$O/bench_windowserver" "$bundle" $cache > "$O/$which-$cache.txt"
        echo "$which, $cache surfaces:" && grep '^time' "$O/$which-$cache.txt"
    done
    cmp <(grep '^hash' "$O/old-$cache.txt") <(grep '^hash' "$O/new-$cache.txt")
    echo "the display was the same after each of $(grep -c '^hash' "$O/new-$cache.txt") frames"
done
