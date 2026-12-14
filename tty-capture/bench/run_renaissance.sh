#!/usr/bin/env bash
# bench/run_renaissance.sh
#
# Run the Renaissance benchmark suite with and without the tty-compressor
# agent, then report:
#   - per-benchmark wall-clock overhead (agent vs. baseline)
#   - compressed log size and compression ratio
#   - total tty writes captured
#
# Usage:
#   cd <project-root>
#   bash bench/run_renaissance.sh [options]
#
# Options:
#   --jar <path>        path to renaissance JAR (downloads 0.16.1 if absent)
#   --java <path>       java binary to use (default: java on PATH)
#   --reps <n>          benchmark repetitions per run (default: 3)
#   --workloads <list>  comma-separated workload names (default: see WORKLOADS)
#   --agent <path>      path to libtty_compressor.{so,dylib} (default: build/)
#   --outdir <path>     where to write results (default: bench/results)
#   --skip-baseline     skip the no-agent run (useful when re-running agent only)
#
# Workloads chosen for high JIT activity (many tty writes per run):
#   dotty           Scala 3 compiler: extremely JIT-intensive
#   finagle-http    RPC framework: many short-lived requests, high compile rate
#   akka-uct        Actor-based tree benchmark: lots of lambda compilation
#   scala-kmeans    Functional k-means: tight numeric loops
#
# Requirements:
#   - java (JRE 11+, SapMachine recommended)
#   - curl (for JAR download)
#   - gunzip, wc (for log stats)
#   - awk (for arithmetic)

set -euo pipefail

# ── Defaults ──────────────────────────────────────────────────────────────────

RENAISSANCE_JAR=""
JAVA="${JAVA:-java}"
REPS=3
WORKLOADS="dotty,finagle-http,akka-uct,scala-kmeans"
AGENT_LIB=""
OUTDIR="bench/results"
SKIP_BASELINE=0
RENAISSANCE_VERSION="0.16.1"
RENAISSANCE_URL="https://github.com/renaissance-benchmarks/renaissance/releases/download/v${RENAISSANCE_VERSION}/renaissance-mit-${RENAISSANCE_VERSION}.jar"

# ── Argument parsing ───────────────────────────────────────────────────────────

while [[ $# -gt 0 ]]; do
    case "$1" in
        --jar)       RENAISSANCE_JAR="$2"; shift 2 ;;
        --java)      JAVA="$2";            shift 2 ;;
        --reps)      REPS="$2";            shift 2 ;;
        --workloads) WORKLOADS="$2";       shift 2 ;;
        --agent)     AGENT_LIB="$2";       shift 2 ;;
        --outdir)    OUTDIR="$2";          shift 2 ;;
        --skip-baseline) SKIP_BASELINE=1;  shift   ;;
        *) echo "Unknown option: $1" >&2; exit 1 ;;
    esac
done

# ── Resolve agent path ─────────────────────────────────────────────────────────

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

if [[ -z "$AGENT_LIB" ]]; then
    for candidate in \
        "${PROJECT_DIR}/build/libtty_compressor.dylib" \
        "${PROJECT_DIR}/build/libtty_compressor.so"; do
        if [[ -f "$candidate" ]]; then
            AGENT_LIB="$candidate"
            break
        fi
    done
fi

if [[ -z "$AGENT_LIB" || ! -f "$AGENT_LIB" ]]; then
    echo "ERROR: could not find libtty_compressor agent. Build with 'make' first or pass --agent <path>." >&2
    exit 1
fi

# ── Resolve/download Renaissance JAR ──────────────────────────────────────────

if [[ -z "$RENAISSANCE_JAR" ]]; then
    RENAISSANCE_JAR="${SCRIPT_DIR}/renaissance-mit-${RENAISSANCE_VERSION}.jar"
fi

if [[ ! -f "$RENAISSANCE_JAR" ]]; then
    echo "Downloading Renaissance ${RENAISSANCE_VERSION} from ${RENAISSANCE_URL} ..."
    if command -v curl &>/dev/null; then
        curl -fsSL -o "$RENAISSANCE_JAR" "$RENAISSANCE_URL"
    elif command -v wget &>/dev/null; then
        wget -q -O "$RENAISSANCE_JAR" "$RENAISSANCE_URL"
    else
        echo "ERROR: neither curl nor wget is available. Download manually:" >&2
        echo "  $RENAISSANCE_URL" >&2
        exit 1
    fi
    echo "Downloaded: $RENAISSANCE_JAR"
fi

# ── Prepare output directory ───────────────────────────────────────────────────

mkdir -p "$OUTDIR"
TIMESTAMP=$(date '+%Y%m%d_%H%M%S')
RESULT_FILE="${OUTDIR}/results_${TIMESTAMP}.txt"
LOG_DIR="${OUTDIR}/logs_${TIMESTAMP}"
mkdir -p "$LOG_DIR"

log() { echo "$*" | tee -a "$RESULT_FILE"; }

# ── JVM / agent info ───────────────────────────────────────────────────────────

JVM_VER=$("$JAVA" -version 2>&1 | head -1)
AGENT_SIZE=$(ls -lh "$AGENT_LIB" | awk '{print $5}')

log "============================================================"
log "tty-compressor Renaissance benchmark"
log "$(date)"
log "------------------------------------------------------------"
log "JVM:       $JVM_VER"
log "Agent:     $AGENT_LIB  ($AGENT_SIZE)"
log "JAR:       $RENAISSANCE_JAR"
log "Workloads: $WORKLOADS"
log "Reps:      $REPS"
log "============================================================"
log ""

# ── Common JVM flags ──────────────────────────────────────────────────────────

JVM_FLAGS=(
    -Xms512m -Xmx2g
    -XX:+UseG1GC
    -XX:+PrintCompilation
    -Xlog:disable
    --no-jvm-check          # Renaissance: skip JVM compatibility warning
)

# ── Helper: run one Renaissance workload, return wall-clock seconds ────────────

run_workload() {
    local label="$1"     # "baseline" or "agent"
    local workload="$2"
    local extra_flags=("${@:3}")

    local gz_dir="${LOG_DIR}/${label}"
    mkdir -p "$gz_dir"

    local t0 t1 elapsed
    t0=$(date +%s%N)

    "$JAVA" "${JVM_FLAGS[@]}" "${extra_flags[@]}" \
        -jar "$RENAISSANCE_JAR" \
        -r "$REPS" \
        "$workload" \
        2>"${LOG_DIR}/${label}_${workload}_stderr.txt" \
        >"${LOG_DIR}/${label}_${workload}_stdout.txt" \
        || true

    t1=$(date +%s%N)
    elapsed=$(( (t1 - t0) / 1000000 ))  # ms
    echo "$elapsed"
}

# ── Run loop ───────────────────────────────────────────────────────────────────

IFS=',' read -ra WORKLOAD_LIST <<< "$WORKLOADS"

log "Workload            Baseline(ms)  Agent(ms)  Delta(ms)  Overhead   LogRaw   LogGz  Ratio  Writes"
log "--------            ------------  ---------  ---------  --------   ------   -----  -----  ------"

total_baseline=0
total_agent=0

for workload in "${WORKLOAD_LIST[@]}"; do
    # --- Baseline run ---
    baseline_ms=0
    if [[ "$SKIP_BASELINE" -eq 0 ]]; then
        printf "  %-18s  running baseline ..." "$workload"
        baseline_ms=$(run_workload "baseline" "$workload")
        printf " done (%d ms)\n" "$baseline_ms"
        total_baseline=$(( total_baseline + baseline_ms ))
    fi

    # --- Agent run ---
    printf "  %-18s  running agent ..." "$workload"

    # Move any pre-existing log files out of the way
    rm -f "${LOG_DIR}/agent/${workload}"_log_file_*.gz 2>/dev/null || true

    agent_ms=$(run_workload "agent" "$workload" \
        "-agentpath:${AGENT_LIB}=logdir=${LOG_DIR}/agent")
    printf " done (%d ms)\n" "$agent_ms"
    total_agent=$(( total_agent + agent_ms ))

    # --- Log stats ---
    gz_file=$(ls -t "${LOG_DIR}/agent"/log_file_*.gz 2>/dev/null | head -1 || true)
    raw_bytes=0
    gz_bytes=0
    ratio="N/A"
    write_count=0

    if [[ -n "$gz_file" && -f "$gz_file" ]]; then
        raw_bytes=$(gunzip -c "$gz_file" | wc -c | tr -d ' ')
        gz_bytes=$(stat -f%z "$gz_file" 2>/dev/null || stat -c%s "$gz_file" 2>/dev/null || echo 0)
        write_count=$(gunzip -c "$gz_file" | wc -l | tr -d ' ')
        if [[ "$gz_bytes" -gt 0 ]]; then
            ratio=$(awk "BEGIN { printf \"%.1fx\", $raw_bytes / $gz_bytes }")
        fi
    fi

    # --- Overhead ---
    delta=0
    overhead="N/A"
    if [[ "$baseline_ms" -gt 0 ]]; then
        delta=$(( agent_ms - baseline_ms ))
        overhead=$(awk "BEGIN { printf \"%+.2f%%\", ($delta / $baseline_ms) * 100 }")
    fi

    raw_kb=$(awk "BEGIN { printf \"%.1f KB\", $raw_bytes / 1024 }")
    gz_kb=$(awk "BEGIN { printf \"%.1f KB\", $gz_bytes / 1024 }")

    log "$(printf "%-20s  %12d  %9d  %+9d  %8s  %7s  %6s  %5s  %6d" \
        "$workload" "$baseline_ms" "$agent_ms" "$delta" "$overhead" \
        "$raw_kb" "$gz_kb" "$ratio" "$write_count")"
done

log ""
log "Totals: baseline=${total_baseline} ms  agent=${total_agent} ms"
if [[ "$total_baseline" -gt 0 ]]; then
    total_overhead=$(awk "BEGIN { printf \"%+.2f%%\", (($total_agent - $total_baseline) / $total_baseline) * 100 }")
    log "Total overhead: ${total_overhead}"
fi

log ""
log "Results written to: $RESULT_FILE"
log "Logs in:            $LOG_DIR"
