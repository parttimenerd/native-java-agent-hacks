#!/usr/bin/env bash
# Heap dumps of Renaissance benchmarks (https://renaissance.dev) while they
# run, with and without fork-heap-dumper.
#
#   bench/renaissance.sh <renaissance-gpl-*.jar> <dump dir on disk> [heap_gb] [benchmarks...]
set -euo pipefail
JAR=${1:?renaissance jar}
OUT=${2:?dump directory}
HEAP_GB=${3:-8}
shift 3 || true
BENCHMARKS=("$@")
[ ${#BENCHMARKS[@]} -eq 0 ] && BENCHMARKS=(page-rank finagle-chirper akka-uct neo4j-analytics)
B=$(dirname "$0")/bench.sh

for b in "${BENCHMARKS[@]}"; do
    # -r: enough repetitions to keep running through warm-up and all dumps
    run() { WARMUP_S=${WARMUP_S:-60} "$B" "$b" "$OUT" "$HEAP_GB" -- -jar "$JAR" -r 100000 "$b" |
                grep -E '^(#|RESULT)'; }
    MODE=normal run
    MODE=fork run
    MODE=fork JVM_OPTS=-XX:+UseTransparentHugePages run
done
