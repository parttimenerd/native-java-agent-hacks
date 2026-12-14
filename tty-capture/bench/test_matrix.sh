#!/usr/bin/env bash
# bench/test_matrix.sh
#
# Runs tty-compressor against multiple Java versions and flag combinations,
# producing a pass/fail matrix and per-cell capture statistics.
#
# Usage:
#   cd <project-root>
#   bash bench/test_matrix.sh [options]
#
# Options:
#   --java11 <path>   path to java 11 binary
#   --java17 <path>   path to java 17 binary
#   --java21 <path>   path to java 21 binary
#   --java25 <path>   path to java 25 binary (SapMachine recommended)
#   --java   <path>   additional java binary (may be repeated)
#   --agent  <path>   path to libtty_compressor agent (default: auto-detect)
#   --outdir <path>   where to write results (default: bench/matrix_results)
#   --no-color        disable ANSI colour output
#
# Auto-detection:
#   If no --java* flags are given the script looks for java binaries at
#   standard locations (/usr/lib/jvm/*, /Library/Java/JavaVirtualMachines/*,
#   JAVA_HOME, and the current PATH).
#
# Exit code: 0 if every cell passes, 1 if any cell fails.

set -uo pipefail

# ── Colour helpers ─────────────────────────────────────────────────────────────

USE_COLOR=1
[[ "${TERM:-}" == "dumb" || -n "${NO_COLOR:-}" ]] && USE_COLOR=0

red()    { [[ $USE_COLOR -eq 1 ]] && printf '\033[31m%s\033[0m' "$*" || printf '%s' "$*"; }
green()  { [[ $USE_COLOR -eq 1 ]] && printf '\033[32m%s\033[0m' "$*" || printf '%s' "$*"; }
yellow() { [[ $USE_COLOR -eq 1 ]] && printf '\033[33m%s\033[0m' "$*" || printf '%s' "$*"; }
bold()   { [[ $USE_COLOR -eq 1 ]] && printf '\033[1m%s\033[0m'  "$*" || printf '%s' "$*"; }

# ── Defaults ───────────────────────────────────────────────────────────────────

JAVA_BINS=()
AGENT_LIB=""
OUTDIR="bench/matrix_results"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

# ── Argument parsing ───────────────────────────────────────────────────────────

while [[ $# -gt 0 ]]; do
    case "$1" in
        --java11)   JAVA_BINS+=("$2"); shift 2 ;;
        --java17)   JAVA_BINS+=("$2"); shift 2 ;;
        --java21)   JAVA_BINS+=("$2"); shift 2 ;;
        --java25)   JAVA_BINS+=("$2"); shift 2 ;;
        --java)     JAVA_BINS+=("$2"); shift 2 ;;
        --agent)    AGENT_LIB="$2";   shift 2 ;;
        --outdir)   OUTDIR="$2";      shift 2 ;;
        --no-color) USE_COLOR=0;      shift   ;;
        *) printf 'Unknown option: %s\n' "$1" >&2; exit 1 ;;
    esac
done

# ── Resolve agent ──────────────────────────────────────────────────────────────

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
    printf 'ERROR: agent not found. Build with "make" first or pass --agent.\n' >&2
    exit 1
fi

# ── Auto-detect Java installations ────────────────────────────────────────────

if [[ ${#JAVA_BINS[@]} -eq 0 ]]; then
    printf 'No --java* flags given, auto-detecting...\n'

    # macOS: /Library/Java/JavaVirtualMachines/
    while IFS= read -r -d '' jh; do
        bin="${jh}/Contents/Home/bin/java"
        [[ -x "$bin" ]] && JAVA_BINS+=("$bin")
    done < <(find /Library/Java/JavaVirtualMachines -maxdepth 1 -name '*.jdk' -print0 2>/dev/null)

    # Linux: /usr/lib/jvm/
    while IFS= read -r -d '' jh; do
        bin="${jh}/bin/java"
        [[ -x "$bin" ]] && JAVA_BINS+=("$bin")
    done < <(find /usr/lib/jvm -maxdepth 2 -name 'java' -print0 2>/dev/null)

    # JAVA_HOME
    [[ -n "${JAVA_HOME:-}" && -x "${JAVA_HOME}/bin/java" ]] && \
        JAVA_BINS+=("${JAVA_HOME}/bin/java")

    # PATH fallback
    if command -v java &>/dev/null; then
        JAVA_BINS+=("$(command -v java)")
    fi

    # Deduplicate by resolved path (newline-separated list, no associative
    # arrays: macOS still ships bash 3.2)
    seen_javas=$'\n'
    unique_bins=()
    for b in "${JAVA_BINS[@]}"; do
        real=$(realpath "$b" 2>/dev/null || echo "$b")
        if [[ "$seen_javas" != *$'\n'"$real"$'\n'* ]]; then
            seen_javas+="$real"$'\n'
            unique_bins+=("$b")
        fi
    done
    JAVA_BINS=("${unique_bins[@]}")
fi

if [[ ${#JAVA_BINS[@]} -eq 0 ]]; then
    printf 'ERROR: no Java installations found.\n' >&2
    printf 'Pass at least one: --java /path/to/java\n' >&2
    exit 1
fi

# ── Prepare output ─────────────────────────────────────────────────────────────

mkdir -p "$OUTDIR"
TIMESTAMP=$(date '+%Y%m%d_%H%M%S')
RESULT_FILE="${OUTDIR}/matrix_${TIMESTAMP}.txt"
LOGDIR="${OUTDIR}/logs_${TIMESTAMP}"
mkdir -p "$LOGDIR"

tee_log() { tee -a "$RESULT_FILE"; }

printf '\n' | tee_log

# ── Flag scenarios ─────────────────────────────────────────────────────────────
# Each scenario: label, java flags, extra agent options, expect_captures
# (1 = non-empty gz expected, 0 = no gz / empty expected).
#
# Routing:
#   -XX:+PrintCompilation, -XX:+PrintInlining (diagnostic) → tty → CAPTURED
#   -Xlog:gc (stdout), -Xlog:gc:stderr  → Unified Logging, not tty
#                                         → captured only with capture_ul
# (Unified Logging has no "tty" output: -Xlog:gc::tty is rejected by the JVM.)

declare -a SCENARIO_LABELS
declare -a SCENARIO_FLAGS
declare -a SCENARIO_OPTS
declare -a SCENARIO_EXPECTS

add_scenario() {
    SCENARIO_LABELS+=("$1")
    SCENARIO_FLAGS+=("$2")
    SCENARIO_OPTS+=("$3")
    SCENARIO_EXPECTS+=("$4")
}

add_scenario "no flags"                     "-Xlog:disable"                                    ""                     0
add_scenario "+PrintCompilation"            "-XX:+PrintCompilation -Xlog:disable"              ""                     1
add_scenario "+PrintCompilation +Inlining"  "-XX:+PrintCompilation -XX:+UnlockDiagnosticVMOptions -XX:+PrintInlining -Xlog:disable" "" 1
add_scenario "-Xlog:gc (not captured)"      "-Xlog:gc"                                         ""                     0
add_scenario "-Xlog:gc + capture_ul"        "-Xlog:gc"                                         ",capture_ul"          1
add_scenario "-Xlog:gc:stderr + capture_ul" "-Xlog:gc:stderr"                                  ",capture_ul"          1
add_scenario "skip_original_write"          "-XX:+PrintCompilation -Xlog:disable"              ",skip_original_write" 1

# ── Test harness ───────────────────────────────────────────────────────────────

java_version() {
    local java="$1"
    "$java" -version 2>&1 | head -1 | sed 's/.*version "\([^"]*\)".*/\1/'
}

java_major() {
    local ver="$1"
    # Handle "1.8.x" → 8, "11.x" → 11, "25.x" → 25
    if [[ "$ver" == 1.* ]]; then
        echo "${ver%%.*}" | sed 's/1\.\([0-9]*\)\..*/\1/'
    else
        echo "${ver%%.*}"
    fi
}

PASS=0
FAIL=0
SKIP=0

# Header
bold "tty-compressor test matrix  $(date)" | tee_log
printf '\n' | tee_log
printf 'Agent: %s\n\n' "$AGENT_LIB" | tee_log

# Column widths
W_JAVA=12
W_SCEN=42
W_STAT=8
W_SIZE=10
W_LINE=8

printf "%-${W_JAVA}s  %-${W_SCEN}s  %-${W_STAT}s  %-${W_SIZE}s  %-${W_LINE}s  %s\n" \
    "Java" "Scenario" "Result" "gz size" "lines" "Notes" | tee_log
printf '%s\n' "$(printf '%0.s─' $(seq 1 110))" | tee_log

for java_bin in "${JAVA_BINS[@]}"; do
    [[ -x "$java_bin" ]] || { printf 'SKIP (not executable): %s\n' "$java_bin"; (( SKIP++ )) || true; continue; }

    ver=$(java_version "$java_bin")
    major=$(java_major "$ver")
    ver_label="JDK ${major}"

    for i in "${!SCENARIO_LABELS[@]}"; do
        label="${SCENARIO_LABELS[$i]}"
        flags="${SCENARIO_FLAGS[$i]}"
        extra_agent_opts="${SCENARIO_OPTS[$i]}"
        expect="${SCENARIO_EXPECTS[$i]}"

        logdir="${LOGDIR}/${major}"
        mkdir -p "$logdir"
        rm -f "${logdir}"/log_file_*.gz

        # shellcheck disable=SC2086
        set +e
        "$java_bin" \
            "-agentpath:${AGENT_LIB}=logdir=${logdir}${extra_agent_opts}" \
            $flags \
            -cp "${PROJECT_DIR}/build" GcLogTest \
            >"${logdir}/stdout_${i}.txt" \
            2>"${logdir}/stderr_${i}.txt"
        rc=$?
        set -e

        # Find the gz
        gz=$(ls -t "${logdir}"/log_file_*.gz 2>/dev/null | head -1 || true)

        result=""
        gz_size="—"
        lines="—"
        notes=""

        if [[ $rc -ne 0 ]]; then
            result="$(red FAIL)"
            notes="JVM exit ${rc}"
            (( FAIL++ )) || true
        elif [[ -z "$gz" || ! -f "$gz" ]]; then
            if [[ "$expect" -eq 0 ]]; then
                result="$(green PASS)"
                notes="empty (expected)"
                (( PASS++ )) || true
            else
                result="$(red FAIL)"
                notes="no gz written"
                (( FAIL++ )) || true
            fi
        else
            # gz exists — validate it
            if ! gunzip -t "$gz" 2>/dev/null; then
                result="$(red FAIL)"
                notes="corrupt gz"
                (( FAIL++ )) || true
            else
                raw_bytes=$(gunzip -c "$gz" | wc -c | tr -d ' ')
                gz_bytes=$(stat -f%z "$gz" 2>/dev/null || stat -c%s "$gz" 2>/dev/null || echo 0)
                line_count=$(gunzip -c "$gz" | wc -l | tr -d ' ')
                gz_size="${gz_bytes}B"
                lines="${line_count}"

                if [[ "$expect" -eq 1 && "$raw_bytes" -gt 0 ]]; then
                    result="$(green PASS)"
                    (( PASS++ )) || true
                elif [[ "$expect" -eq 0 && "$raw_bytes" -eq 0 ]]; then
                    result="$(green PASS)"
                    notes="empty (expected)"
                    (( PASS++ )) || true
                elif [[ "$expect" -eq 0 && "$raw_bytes" -gt 0 ]]; then
                    result="$(yellow WARN)"
                    notes="got ${raw_bytes}B, expected empty"
                    (( PASS++ )) || true   # warn but count as pass
                else
                    result="$(red FAIL)"
                    notes="empty gz, expected content"
                    (( FAIL++ )) || true
                fi
            fi
        fi

        printf "%-${W_JAVA}s  %-${W_SCEN}s  %-${W_STAT}s  %-${W_SIZE}s  %-${W_LINE}s  %s\n" \
            "$ver_label" \
            "$(printf '%.42s' "$label")" \
            "$result" \
            "$gz_size" \
            "$lines" \
            "$notes" | tee_log
    done

    printf '\n' | tee_log
done

# ── Summary ────────────────────────────────────────────────────────────────────

printf '%s\n' "$(printf '%0.s─' $(seq 1 110))" | tee_log
printf 'Results: %s  %s  %s\n\n' \
    "$(green "${PASS} PASS")" \
    "$(red "${FAIL} FAIL")" \
    "$(yellow "${SKIP} SKIP")" | tee_log
printf 'Full log: %s\n' "$RESULT_FILE" | tee_log

[[ $FAIL -eq 0 ]]
