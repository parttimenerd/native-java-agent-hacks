#!/usr/bin/env bash
# collect_training_data.sh — run Renaissance under multiple JDK/JFR-config combos
# and collect JFR files for zstd dictionary training.
#
# Usage: collect_training_data.sh <renaissance_jar> <outdir> [jdk_home ...]
#
# Runs 'all' benchmarks (tolerating failures) for each (jdk, config) pair.
# Output: <outdir>/jdk<N>_<config>.jfr
#
# Configs: default, profile, gc, gc_details
# JDKs: positional args, or auto-detected from sdkman

set -euo pipefail

RENAISSANCE_JAR="${1:?usage: $0 <renaissance_jar> <outdir> [jdk_home ...]}"
OUTDIR="${2:?usage: $0 <renaissance_jar> <outdir> [jdk_home ...]}"
shift 2

CONFIGS=(default profile gc gc_details)
SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

mkdir -p "$OUTDIR"

# Compile CollectJfr if needed
if [[ ! -f "$SCRIPT_DIR/CollectJfr.class" ]]; then
    javac "$SCRIPT_DIR/CollectJfr.java" -d "$SCRIPT_DIR"
fi

# Collect JDK homes from args, falling back to sdkman auto-detection
JDKS=("$@")
if [[ ${#JDKS[@]} -eq 0 ]]; then
    for candidate in \
        "$HOME/.sdkman/candidates/java/25-sapmchn" \
        "$HOME/.sdkman/candidates/java/21-sapmchn" \
        "$HOME/.sdkman/candidates/java/21.0.10.0.1" \
        "$HOME/Library/Java/JavaVirtualMachines/sapmachine-21/Contents/Home"
    do
        [[ -x "$candidate/bin/java" ]] && JDKS+=("$candidate")
    done
fi

if [[ ${#JDKS[@]} -eq 0 ]]; then
    echo "ERROR: no JDK homes found" >&2; exit 1
fi

echo "=== JFR training data collection ==="
for jdk in "${JDKS[@]}"; do
    echo "  JDK: $("$jdk/bin/java" -version 2>&1 | head -1)  [$jdk]"
done
echo "  Configs: ${CONFIGS[*]}"
echo "  Output:  $OUTDIR"
echo ""

run_one() {
    local jdk="$1" config="$2"
    local jver
    jver=$("$jdk/bin/java" -version 2>&1 | grep -oE '"[0-9][^"]*"' | head -1 | tr -d '"')
    local jver_short
    jver_short=$(echo "$jver" | grep -oE '^[0-9]+')
    local label="jdk${jver_short}_${config}"
    local out="$OUTDIR/${label}.jfr"
    local log="$OUTDIR/${label}.log"
    local jfc="$jdk/lib/jfr/${config}.jfc"

    if [[ -f "$out" && $(wc -c < "$out") -gt 65536 ]]; then
        echo "  SKIP $label ($(du -h "$out" | cut -f1) already exists)"
        return
    fi

    if [[ ! -f "$jfc" ]]; then
        echo "  SKIP $label (no $jfc)"
        return
    fi

    echo "  RUN  $label ..."
    "$jdk/bin/java" \
        -XX:StartFlightRecording="settings=$jfc,filename=$out,dumponexit=true" \
        -cp "$SCRIPT_DIR" \
        CollectJfr "$RENAISSANCE_JAR" \
        > "$log" 2>&1 || true

    if [[ -f "$out" && $(wc -c < "$out") -gt 65536 ]]; then
        echo "  DONE $label — $(du -h "$out" | cut -f1)"
    else
        echo "  WARN $label — output missing or too small (see $log)"
        [[ -f "$log" ]] && tail -5 "$log" | sed 's/^/    /'
    fi
}

# Run all configs for each JDK; different JDKs run in parallel
for jdk in "${JDKS[@]}"; do
    (
        for config in "${CONFIGS[@]}"; do
            run_one "$jdk" "$config"
        done
    ) &
done

wait

echo ""
echo "=== Collection complete ==="
ls -lh "$OUTDIR"/*.jfr 2>/dev/null || echo "(no .jfr files)"
echo ""
total=$(find "$OUTDIR" -name "*.jfr" -exec wc -c {} \; 2>/dev/null | awk '{s+=$1} END {printf "%.0f", s/1024/1024}')
echo "Total training data: ${total} MB"
