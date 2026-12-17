#!/usr/bin/env bash
# One benchmark run: start a Java workload, take jcmd heap dumps, report the
# application pause and — with the agent — the extra memory of the fork.
#
#   MODE=fork|normal [JVM_OPTS="..."] [WITH_GZ=1] [WARMUP_S=60] \
#     bench/bench.sh <label> <dump dir on disk> <heap_gb> -- <java args after the JVM flags>
#
# MODE=fork loads the agent; MODE=normal takes the same dumps without it
# (parallel, then single-threaded).
#
# Pause: the "HeapDumper" safepoint's Total from -Xlog:safepoint (all Java
# threads stopped).  Allocation rate: from the GC log, over the 30 s before
# the dump.  Extra memory (Linux): the child's peak private memory —
# the pages copy-on-write had to copy, plus the child's own buffers.  Use a
# dump directory on a real disk: on a tmpfs the dump file would occupy memory.
set -euo pipefail

LABEL=${1:?label}
OUT=${2:?dump directory}
HEAP_GB=${3:?heap_gb}
shift 3
[ "${1:-}" = "--" ] && shift
MODE=${MODE:-fork}
WARMUP_S=${WARMUP_S:-60}
HERE=$(cd "$(dirname "$0")/.." && pwd)
case "$(uname -s)" in Darwin) EXT=dylib ;; *) EXT=so ;; esac
AGENT=$HERE/build/libfork_heap_dumper.$EXT
TAG="workload=$LABEL mode=$MODE heap=${HEAP_GB}g${JVM_OPTS:+ $JVM_OPTS}"

size_b() { stat -c %s "$1" 2>/dev/null || stat -f %z "$1"; }
rss_mb() { echo $(( $(ps -o rss= -p "$1" | tr -d ' ') / 1024 )); }
now_ms() { python3 -c 'import time; print(int(time.time() * 1000))'; }
# Allocation rate (MB/s) over the last <window> seconds of the GC log: the
# heap growth between consecutive GCs ("before" of one minus "after" of the
# previous) is what the application allocated.
alloc_mb_s() { # window_s
    python3 - "$OUT/gc.log" "$1" <<'PY'
import re, sys
pat = re.compile(r"\[([\d.]+)s\].*GC\(\d+\) Pause.* (\d+)M->(\d+)M\(")
gcs = [(float(t), int(b), int(a)) for t, b, a in
       (m.groups() for m in map(pat.search, open(sys.argv[1])) if m)]
if len(gcs) < 2: print("?"); sys.exit()
end = gcs[-1][0]
w = [g for g in gcs if g[0] >= end - float(sys.argv[2])] or gcs[-2:]
prev = [g for g in gcs if g[0] < w[0][0]]
if prev: w = [prev[-1]] + w
alloc = sum(max(0, cur[1] - last[2]) for last, cur in zip(w, w[1:]))
span = w[-1][0] - w[0][0]
print(f"{alloc / span:.0f}" if span > 0 else "?")
PY
}

last_pause_ms() {
    grep 'Safepoint "HeapDumper"' "$OUT/safepoint.log" | tail -1 |
        sed -E 's/.*Total: ([0-9]+) ns.*/\1/' | awk '{printf "%.0f", $1/1e6}'
}

mkdir -p "$OUT"
rm -f "$OUT"/*.hprof* "$OUT/safepoint.log" "$OUT/gc.log" "$OUT/app.log"
AGENT_OPT=()
if [ "$MODE" = fork ]; then AGENT_OPT=(-agentpath:"$AGENT"=timeout=3600); fi

# shellcheck disable=SC2086
java -Xms${HEAP_GB}g -Xmx${HEAP_GB}g ${JVM_OPTS:-} "${AGENT_OPT[@]}" \
     -Xlog:safepoint:file="$OUT/safepoint.log" -Xlog:gc:file="$OUT/gc.log":uptime \
     "$@" >"$OUT/app.log" 2>&1 &
APP=$!
trap 'kill $APP 2>/dev/null || true' EXIT
for _ in $(seq 1 "$WARMUP_S"); do
    kill -0 $APP 2>/dev/null || { tail -20 "$OUT/app.log"; exit 1; }
    sleep 1
done
echo "# $TAG rss_mb=$(rss_mb $APP)"

dump() { # name file jcmd-args...
    local name=$1 file=$2 n t0 t1 extra=""
    shift 2
    n=$(grep -c 'complete path\|FAILED\|in-process' "$OUT/app.log" || true)
    local rate
    rate=$(alloc_mb_s 30)
    t0=$(now_ms)
    jcmd $APP GC.heap_dump "$@" "$OUT/$file" >/dev/null
    t1=$(now_ms)
    if [ "$MODE" = fork ]; then
        until [ "$(grep -c 'complete path\|FAILED\|in-process' "$OUT/app.log")" -gt "$n" ]; do sleep 1; done
        extra=$(grep 'complete path\|FAILED\|in-process' "$OUT/app.log" | tail -1 |
                sed -E 's/.*fork-heap-dumper: //; s/path=[^ ]+ //; s/child_pid=[0-9]+ ?//')
    fi
    echo "RESULT $TAG dump=$name alloc_mb_s=$rate pause_ms=$(last_pause_ms) jcmd_ms=$(( t1 - t0 ))" \
         "file_mb=$(( $(size_b "$OUT/$file") / 1048576 )) $extra"
    rm -f "$OUT/$file"
    sleep 15
}

if [ "$MODE" = fork ]; then
    dump fork fork.hprof
    if [ -n "${WITH_GZ:-}" ]; then dump fork-gz fork.hprof.gz -gz=1; fi
else
    dump parallel normal.hprof -all
    if [ -n "${WITH_GZ:-}" ]; then dump parallel-gz normal.hprof.gz -all -gz=1; fi
    dump serial normal.hprof -all -parallel=1
fi
