#!/usr/bin/env bash
# package-release.sh — build the release agents and collect them into dist/.
#
# Used by CI (to prove the release still packages on every push) and by the
# nightly release workflow. Only agents with no third-party runtime
# dependencies are shipped as binaries, so a downloaded library loads on any
# machine with a matching JDK.
#
# Usage: scripts/package-release.sh [OUT_DIR]     (default: dist)
# Output: <OUT_DIR>/lib<agent>-<platform>.<dylib|so> plus, with --java,
#         the platform-independent files (Java API classes, READMEs).
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=dist
WITH_JAVA=0
for arg in "$@"; do
    case "$arg" in
        --java) WITH_JAVA=1 ;;
        *) OUT=$arg ;;
    esac
done

case "$(uname -s)-$(uname -m)" in
    Darwin-arm64)  PLAT=aarch64-apple-darwin; EXT=dylib ;;
    Linux-x86_64)  PLAT=x86_64-linux;         EXT=so ;;
    Linux-aarch64) PLAT=aarch64-linux;        EXT=so ;;
    *) echo "package-release: unsupported platform $(uname -s)-$(uname -m)" >&2; exit 1 ;;
esac

# directory : library base names built there
RELEASE_AGENTS=(
    "experiments/heap-dumper-sanitizer:heap_dumper_sanitizer"
    "tty-capture:tty_compressor tty_jfr tty_ws"
    "gc-toggle:gc_toggle"
)

mkdir -p "$OUT"
for entry in "${RELEASE_AGENTS[@]}"; do
    dir=${entry%%:*}
    make -C "$REPO/$dir" all >/dev/null
    for lib in ${entry#*:}; do
        src="$REPO/$dir/build/lib$lib.$EXT"
        [ -f "$src" ] || { echo "package-release: missing $src" >&2; exit 1; }
        cp "$src" "$OUT/lib$lib-$PLAT.$EXT"
    done
done

if [ "$WITH_JAVA" = 1 ]; then
    cp "$REPO/gc-toggle/GcToggle.java" "$REPO/gc-toggle/build/GcToggle.class" "$OUT/"
    cp "$REPO/gc-toggle/README.md" "$OUT/gc-toggle-README.md"
    cp "$REPO/experiments/heap-dumper-sanitizer/README.md" "$OUT/heap-dumper-sanitizer-README.md"
    cp "$REPO/tty-capture/README.md" "$OUT/tty-capture-README.md"
    cp "$REPO/LICENSE" "$REPO/NOTICE" "$OUT/"
fi

# Smoke test: every packaged library must load into a JVM and run `-version`
# (catches missing runtime dependencies that the build itself won't notice).
for f in "$OUT"/lib*-"$PLAT".$EXT; do
    if ! out=$(java -agentpath:"$f"=quiet -version 2>&1); then
        echo "package-release: $f does not load:" >&2
        echo "$out" >&2
        exit 1
    fi
done

echo "package-release: $(ls "$OUT" | wc -l | tr -d ' ') files in $OUT/ ($PLAT)"
ls -l "$OUT"
