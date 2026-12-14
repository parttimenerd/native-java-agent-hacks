#!/usr/bin/env bash
# bench/measure_overhead.sh
#
# Measures per-write hook overhead by running OverheadBench.java in four
# configurations and comparing results.
#
# Usage:
#   make -C tty-capture bench-overhead     # builds the agent + OverheadBench first
#
# Output: a four-column table showing mean inner-loop time per run,
# from which per-write hook cost is derived.

set -euo pipefail

JAVA="${JAVA:-java}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="${PROJECT_DIR}/build"
AGENT="${BUILD_DIR}/libtty_compressor.$([[ "$(uname -s)" == Darwin ]] && echo dylib || echo so)"

if [[ ! -f "$AGENT" || ! -f "${BUILD_DIR}/OverheadBench.class" ]]; then
    echo "ERROR: $AGENT or OverheadBench.class missing. Run 'make -C tty-capture all' first." >&2
    exit 1
fi

# Capture files go to a scratch dir, never into the source tree.
SCRATCH="$(mktemp -d /tmp/tty-capture-bench.XXXXXX)"
trap 'rm -rf "$SCRATCH"' EXIT

BASE_FLAGS=(-Xlog:disable -cp "$BUILD_DIR")
AGENT_FLAG=("-agentpath:${AGENT}=logdir=${SCRATCH}")
PC_FLAGS=(-XX:+PrintCompilation)

echo "========================================"
echo "tty-compressor hook overhead measurement"
echo "$("$JAVA" -version 2>&1 | head -1)"
echo "========================================"
echo ""

# run_config stores its result in LAST_MEAN (no associative arrays: macOS
# still ships bash 3.2).
LAST_MEAN=""

run_config() {
    local label="$1"
    shift
    printf "  %-40s  ... " "$label"
    local out
    out=$("$JAVA" "$@" "${BASE_FLAGS[@]}" OverheadBench 2>/dev/null)
    local mean
    mean=$(echo "$out" | grep 'mean=' | grep -o 'mean=[0-9,]* ns' | head -1 | tr -d ',' | awk -F= '{print $2}' | awk '{print $1}')
    LAST_MEAN="$mean"
    echo "mean=${mean} ns"
    rm -f "${SCRATCH}"/log_file_*.gz
}

run_config "baseline (no agent, no PrintCompilation)";  b0="$LAST_MEAN"
run_config "baseline + PrintCompilation" "${PC_FLAGS[@]}"; b1="$LAST_MEAN"
run_config "agent loaded, no PrintCompilation" "${AGENT_FLAG[@]}"; a0="$LAST_MEAN"
run_config "agent + PrintCompilation (captures tty)" "${AGENT_FLAG[@]}" "${PC_FLAGS[@]}"; a1="$LAST_MEAN"

echo ""
echo "--------------------------------------------------------------------"

if [[ -n "$b0" && -n "$b1" && -n "$a0" && -n "$a1" ]]; then
    echo ""
    echo "Results:"
    echo "  JIT-logging cost (PrintCompilation alone):   $(( b1 - b0 )) ns / run"
    echo "  Agent load cost  (no tty output):            $(( a0 - b0 )) ns / run"
    echo "  Hook capture cost (agent + PrintCompilation): $(( a1 - b0 )) ns / run"
    echo "  Net hook overhead vs. PrintCompilation alone: $(( a1 - b1 )) ns / run"
    echo ""
    echo "Divide hook overhead by the number of tty-write lines in the gz file"
    echo "to get nanoseconds per captured write."
fi

echo ""
echo "Note: tty writes happen in background JIT threads, not on the"
echo "application critical path. The overhead above is total across all"
echo "JIT compiler threads for the duration of the benchmark run."
