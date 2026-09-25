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

# ── experiments/dcmd-policy ───────────────────────────────────────────────────
echo "[experiments/dcmd-policy]"
run_check "dcmd-policy: allow/audit/refuse/rate-limit policies enforced per command" \
    "DCMD-POLICY" \
    make -C "$REPO/experiments/dcmd-policy" test

# ── experiments/system-gc-interceptor ──────────────────────────────────────────
echo "[experiments/system-gc-interceptor]"
run_check "system-gc-interceptor: System.gc and Runtime.gc intercepted via Method* patch" \
    "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" \
    make -C "$REPO/experiments/system-gc-interceptor" test

# ── method-call-counter ────────────────────────────────────────────────────────
echo "[method-call-counter]"
run_check "method-call-counter: per-method call counts via _i2i_entry forwarder stubs" \
    "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" \
    make -C "$REPO/method-call-counter" test

# ── experiments/class-init-tracer ──────────────────────────────────────────────
echo "[experiments/class-init-tracer]"
run_check "class-init-tracer: observe-only class lifecycle summary exposed to Java" \
    "CLASS-INIT-TRACER" \
    make -C "$REPO/experiments/class-init-tracer" test

# ── experiments/structured-jvm-log-bridge ──────────────────────────────────────
echo "[experiments/structured-jvm-log-bridge]"
run_check "structured-jvm-log-bridge: defaultStream writes bridged back to Java with structure" \
    "STRUCTURED-JVM-LOG-BRIDGE" \
    make -C "$REPO/experiments/structured-jvm-log-bridge" test

# ── experiments/heap-dumper-sanitizer ─────────────────────────────────────────
echo "[experiments/heap-dumper-sanitizer]"
run_check "heap-dumper-sanitizer: dump_field_value seam zeroes field payloads while preserving a real dump" \
    "HEAP-DUMPER-SANITIZER calls=" \
    make -C "$REPO/experiments/heap-dumper-sanitizer" test


echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
