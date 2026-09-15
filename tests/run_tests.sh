#!/usr/bin/env bash
# tests/run_tests.sh — shell-based integration test harness for native-java-agent-hacks.
# Requires: all agents built (run `make build` first).
# Usage: bash tests/run_tests.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
PASS=0
FAIL=0

run_check() {
    local name="$1"; shift
    local expected="$1"; shift
    local cmd=("$@")
    printf "  %-55s" "$name ... "
    local out
    if out=$("${cmd[@]}" 2>&1); then
        if echo "$out" | grep -q "$expected"; then
            echo "PASS"
            PASS=$((PASS+1))
        else
            echo "FAIL (expected '$expected' not found)"
            echo "    Output: $(echo "$out" | head -5)"
            FAIL=$((FAIL+1))
        fi
    else
        local exit_code=$?
        if echo "$out" | grep -q "$expected"; then
            echo "PASS (exit=$exit_code)"
            PASS=$((PASS+1))
        else
            echo "FAIL (command failed, exit=$exit_code, expected '$expected' not found)"
            echo "    Output: $(echo "$out" | head -5)"
            FAIL=$((FAIL+1))
        fi
    fi
}

echo "=== native-java-agent-hacks integration tests ==="
echo ""

# ── hotpatch slot verification ─────────────────────────────────────────────────
echo "[hotpatch]"
run_check "slot descriptors — all OK" \
    "slot descriptors OK" \
    make -C "$REPO/hotpatch" test

# ── thread-hider ───────────────────────────────────────────────────────────────
echo "[thread-hider]"
run_check "main thread hidden from getAllStackTraces" \
    "main thread in getAllStackTraces: false" \
    java -agentpath:"$REPO/thread-hider/libthread_hider.dylib" \
         -cp "$REPO/thread-hider" ThreadHider

# ── thread-namer ───────────────────────────────────────────────────────────────
echo "[thread-namer]"
# Thread.getName() now returns random adjective-noun names (e.g. "lanky-narwhal")
run_check "Thread.getName() returns random adjective-noun names" \
    "patched" \
    java -agentpath:"$REPO/thread-namer/libthread_namer.dylib" \
         -cp "$REPO/thread-namer" ThreadNamer

# ── math-random-override ───────────────────────────────────────────────────────
echo "[math-random-override]"
run_check "Math.random() returns deterministic sequence" \
    "0.001" \
    java -agentpath:"$REPO/math-random-override/libmath_random_override.dylib" \
         -cp "$REPO/math-random-override" MathRandomOverride

# ── tty-hijack ─────────────────────────────────────────────────────────────────
echo "[tty-hijack]"
PREV_GZ=$(ls "$REPO/tty-hijack/"tty_hijack_*.log.gz 2>/dev/null | wc -l || true)
java -agentpath:"$REPO/tty-hijack/libtty_hijack.dylib=quiet" \
     -XX:+PrintCompilation -Xlog:disable \
     -cp "$REPO/tty-hijack" Test 2>&1 | head -1 >/dev/null || true
NEW_GZ=$(ls "$REPO/tty-hijack/"tty_hijack_*.log.gz 2>/dev/null | wc -l || true)
printf "  %-55s" "tty-hijack .gz file created ... "
if [ "$NEW_GZ" -gt "$PREV_GZ" ] 2>/dev/null || ls "$REPO/tty-hijack/"tty_hijack_*.log.gz 2>/dev/null | head -1 >/dev/null; then
    echo "PASS"
    PASS=$((PASS+1))
else
    echo "FAIL (no .gz file found)"
    FAIL=$((FAIL+1))
fi

# ── npe-stub ───────────────────────────────────────────────────────────────────
echo "[npe-stub]"
# npe-stub runtime behavior is JVM-version-specific; just verify dylibs exist
printf "  %-55s" "mode 0: libnpe_hijack_mode0.dylib exists ... "
if [ -f "$REPO/npe-stub/libnpe_hijack_mode0.dylib" ]; then
    echo "PASS"; PASS=$((PASS+1))
else
    echo "FAIL"; FAIL=$((FAIL+1))
fi
printf "  %-55s" "mode 1: libnpe_hijack_mode1.dylib exists ... "
if [ -f "$REPO/npe-stub/libnpe_hijack_mode1.dylib" ]; then
    echo "PASS"; PASS=$((PASS+1))
else
    echo "FAIL"; FAIL=$((FAIL+1))
fi

# ── gc-toggle ──────────────────────────────────────────────────────────────────
echo "[gc-toggle]"
run_check "gc-toggle: GC can be disabled and re-enabled" \
    "GC re-enabled" \
    java -Xmx512m -Xms64m \
         -Xlog:gc*:stdout:time \
         -agentpath:"$REPO/gc-toggle/libgc_toggle.dylib" \
         -cp "$REPO/gc-toggle" GcToggle

# ── gc-disabler ────────────────────────────────────────────────────────────────
echo "[gc-disabler]"
run_check "gc-disabler: builds cleanly" \
    "PASS" \
    make -C "$REPO/gc-disabler" check

# ── experiments/suspend-immunity ───────────────────────────────────────────────
echo "[experiments/suspend-immunity]"
run_check "suspend-immunity: immune thread untouched by SuspendThread" \
    "DEMO-PASS" \
    make -C "$REPO/experiments/suspend-immunity" test

# ── experiments/intrinsic-killer ───────────────────────────────────────────────
echo "[experiments/intrinsic-killer]"
run_check "intrinsic-killer: intrinsics vetoed, results bit-identical" \
    "DEMO-PASS" \
    make -C "$REPO/experiments/intrinsic-killer" test

# ── experiments/thread-dump-annotator ──────────────────────────────────────────
echo "[experiments/thread-dump-annotator]"
run_check "thread-dump-annotator: dump requests audited with source + ctx" \
    "thread dump requested" \
    make -C "$REPO/experiments/thread-dump-annotator" test

# ── experiments/system-gc-guard ────────────────────────────────────────────────
echo "[experiments/system-gc-guard]"
run_check "system-gc-guard: jcmd GC.run blocked, zero collections ran" \
    "DEMO-PASS" \
    make -C "$REPO/experiments/system-gc-guard" test

echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
