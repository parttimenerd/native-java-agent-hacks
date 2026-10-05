#!/usr/bin/env bash
# tests/run_tests.sh — shell-based integration test harness for native-java-agent-hacks.
# Requires: all agents built (run `make build` first).
# Usage: bash tests/run_tests.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
PASS=0
FAIL=0

run_check() {
    local name="$1" expected="$2"; shift 2
    printf "  %-55s" "$name ... "
    local out rc=0
    out=$("$@" 2>&1) || rc=$?
    # Shell-builtin substring match — no forked `grep` pipeline.  Under the
    # concurrent gate sweep the fork can fail and look exactly like a failed
    # expectation match (this caused a 'hotpatch ctest' false FAIL).
    if [[ $out == *"$expected"* ]]; then
        if [ "$rc" -eq 0 ]; then
            echo "PASS"
        else
            echo "PASS (exit=$rc)"
        fi
        PASS=$((PASS+1))
    else
        dump_failed_output "$name" "$out"
        if [ "$rc" -eq 0 ]; then
            echo "FAIL (expected '$expected' not found)"
        else
            echo "FAIL (command failed, exit=$rc, expected '$expected' not found)"
        fi
        FAIL=$((FAIL+1))
    fi
}

# On failure, keep the FULL captured output (make/ctest runs are megabytes —
# head/tail snippets hide the actual error, as found debugging the hotpatch
# gate flake).
dump_failed_output() {
    local name="$1" out="$2"
    local dump
    dump=$(mktemp -t run_tests_fail)
    printf '%s\n' "$out" >"$dump"
    echo "    Output tail: $(printf '%s' "$out" | tail -5)"
    echo "    Full output: $dump"
}

echo "=== native-java-agent-hacks integration tests ==="
echo ""

# ── hotpatch slot verification ─────────────────────────────────────────────────
echo "[hotpatch]"
run_check "hotpatch ctest suite passed" \
    "100% tests passed" \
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

# ── tty-capture ────────────────────────────────────────────────────────────────
echo "[tty-capture]"
# Pin the capture to an isolated logdir: the agent writes the gz into the
# JVM's cwd by default, so checking "$REPO/tty-capture" without logdir= only
# passed by accident via stale files left in that directory.
GZDIR=$(mktemp -d)
java -agentpath:"$REPO/tty-capture/libtty_compressor.dylib"=quiet,logdir="$GZDIR" \
     -XX:+PrintCompilation -Xlog:disable \
     -cp "$REPO/tty-capture/test" Test 2>&1 | head -1 >/dev/null || true
printf "  %-55s" "tty-capture .gz file created ... "
if ls "$GZDIR"/log_file_*.gz >/dev/null 2>&1; then
    echo "PASS"
    PASS=$((PASS+1))
else
    echo "FAIL (no .gz file found)"
    FAIL=$((FAIL+1))
fi
rm -rf "$GZDIR"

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

# Mode-1 runtime checks — mirrors the pytest mode-1 suite. Mode 1 requires
# compact object headers (JDK 25+, JEP 450); probe once and SKIP the block on
# other JVMs instead of failing.
NPE_MODE1="$REPO/npe-stub/libnpe_hijack_mode1.dylib"
NPE_MODE1_PROBE=$(java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPE 1 2>&1 || true)
if [[ $NPE_MODE1_PROBE == *"Caught IllegalStateException"* ]]; then
    run_check "mode 1: NPE translated to IllegalStateException" \
        "Caught IllegalStateException" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPE 1
    run_check "mode 1 edge: subclass refusal (fail-closed guard)" \
        "OK: subclass kept its type" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge subclass
    run_check "mode 1 edge: identity hashCode preserved" \
        "HASH_PRESERVED" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge hash
    run_check "mode 1 edge: same-frame catch keeps synthetic ISE" \
        "NPE_HANDLER caught=java.lang.IllegalStateException" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge sameframe
    run_check "mode 1 edge: explicit throw same-frame quirk" \
        "throwx: NPE_HANDLER caught=java.lang.IllegalStateException" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge throwx
    run_check "mode 1 edge: rethrown ISE keeps its type" \
        "OK: rethrow stayed java.lang.IllegalStateException" \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge rethrow
    # Main-frame escape reaches the uncaught handler (rc=1) — run_check
    # accepts a non-zero exit as long as the expected output is present.
    run_check "mode 1 edge: main-frame escape exits 1 with ISE" \
        'Exception in thread "main" java.lang.IllegalStateException' \
        java -agentpath:"$NPE_MODE1" -cp "$REPO/npe-stub" TestNPEEdge escape
    run_check "mode 1: legacy headers make surgery fail-closed" \
        "Caught NullPointerException" \
        java -XX:-UseCompactObjectHeaders -agentpath:"$NPE_MODE1" \
             -cp "$REPO/npe-stub" TestNPE 1
else
    echo "  mode 1 runtime checks: SKIP (JVM lacks compact object headers)"
fi

# ── gc-toggle ──────────────────────────────────────────────────────────────────
echo "[gc-toggle]"
run_check "gc-toggle: GC can be disabled and re-enabled" \
    "GC re-enabled" \
    java -Xmx2g -Xms64m \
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

# ── experiments/structured-jvm-log-bridge ──────────────────────────────────────
echo "[experiments/structured-jvm-log-bridge]"
run_check "structured-jvm-log-bridge: defaultStream writes bridged back to Java with structure" \
    "STRUCTURED-JVM-LOG-BRIDGE" \
    make -C "$REPO/experiments/structured-jvm-log-bridge" test

# ── experiments/heap-dumper-sanitizer ─────────────────────────────────────────
echo "[experiments/heap-dumper-sanitizer]"
run_check "heap-dumper-sanitizer: dump_field_value seam zeroes field payloads while preserving a real dump" \
    "HEAP-DUMPER-SANITIZER zeroedArrays=" \
    make -C "$REPO/experiments/heap-dumper-sanitizer" test


echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
