#!/usr/bin/env bash
# bench/measure_overhead.sh
#
# Measures per-write hook overhead by running OverheadBench.java in four
# configurations and comparing results.
#
# Usage:
#   cd <project-root>
#   make OverheadBench.class        # or: javac OverheadBench.java
#   bash bench/measure_overhead.sh
#
# Output: a four-column table showing mean inner-loop time per run,
# from which per-write hook cost is derived.

set -euo pipefail

JAVA="${JAVA:-java}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
AGENT="${PROJECT_DIR}/libtty_compressor.dylib"

if [[ ! -f "$AGENT" ]]; then
    echo "ERROR: $AGENT not found. Run 'make' first." >&2
    exit 1
fi

if [[ ! -f "${PROJECT_DIR}/OverheadBench.class" ]]; then
    echo "Compiling OverheadBench.java ..."
    "$JAVA"c -d "$PROJECT_DIR" "${PROJECT_DIR}/OverheadBench.java"
fi

BASE_FLAGS=(-Xlog:disable -cp "$PROJECT_DIR")
PC_FLAGS=(-XX:+PrintCompilation)
AGENT_FLAG=("-agentpath:${AGENT}")

echo "========================================"
echo "tty-compressor hook overhead measurement"
echo "$("$JAVA" -version 2>&1 | head -1)"
echo "========================================"
echo ""

declare -A results

run_config() {
    local label="$1"
    shift
    printf "  %-40s  ... " "$label"
    local out
    out=$("$JAVA" "$@" "${BASE_FLAGS[@]}" OverheadBench 2>/dev/null)
    local mean
    mean=$(echo "$out" | grep 'mean=' | grep -o 'mean=[0-9,]* ns' | head -1 | tr -d ',' | awk -F= '{print $2}' | awk '{print $1}')
    results["$label"]="$mean"
    echo "mean=${mean} ns"
    # Move any created gz files out of the way
    rm -f "${PROJECT_DIR}"/log_file_*.gz 2>/dev/null || true
}

run_config "baseline (no agent, no PrintCompilation)"
run_config "baseline + PrintCompilation"            "${PC_FLAGS[@]}"
run_config "agent loaded, no PrintCompilation"      "${AGENT_FLAG[@]}"
run_config "agent + PrintCompilation (captures tty)" "${AGENT_FLAG[@]}" "${PC_FLAGS[@]}"

echo ""
echo "--------------------------------------------------------------------"

b0="${results["baseline (no agent, no PrintCompilation)"]}"
b1="${results["baseline + PrintCompilation"]}"
a0="${results["agent loaded, no PrintCompilation"]}"
a1="${results["agent + PrintCompilation (captures tty)"]}"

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
