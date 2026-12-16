#!/usr/bin/env bash
# demo.sh — the live part of the 5-minute "Exploring Ideas with Native Java
# Agents" demo. Each step prints the command, waits for Enter, then runs it.
#
# Run from anywhere, e.g. from the repo root: docs/talks/serviceability-meetup/demo.sh tty
#
#   ./demo.sh            all steps (tty-capture, then heap-dumper-sanitizer)
#   ./demo.sh tty        only the tty-capture part
#   ./demo.sh heap       only the heap-dumper-sanitizer part
#   ./demo.sh ws         bonus: live tty view in the browser (Ctrl-C to stop)
#   AUTO=1 ./demo.sh     no pauses (rehearsal / smoke test)
#
# Run `./demo.sh build` once before the talk (builds agents + Checkout.class).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
case "$(uname -s)" in Darwin) EXT=dylib ;; *) EXT=so ;; esac
TTY_JFR=$REPO/tty-capture/build/libtty_jfr.$EXT
TTY_WS=$REPO/tty-capture/build/libtty_ws.$EXT
SANITIZER=$REPO/experiments/heap-dumper-sanitizer/build/libheap_dumper_sanitizer.$EXT
VERIFY=$REPO/experiments/heap-dumper-sanitizer/verify_hprof.py
OUT=${DEMO_OUT:-/tmp/meetup-demo}
CARD=4111-1111-1111-1111

bold=$'\e[1m'; dim=$'\e[2m'; cyan=$'\e[36m'; reset=$'\e[0m'

say()  { printf '\n%s# %s%s\n' "$bold" "$*" "$reset"; }
# Show a command, wait for Enter, run it.
step() {
    printf '%s$ %s%s' "$cyan" "$*" "$reset"
    if [ -z "${AUTO:-}" ]; then read -r _; else echo; fi
    eval "$@" || true   # a "| head" may SIGPIPE the producer
}

build() {
    make -C "$REPO/tty-capture" all >/dev/null
    make -C "$REPO/experiments/heap-dumper-sanitizer" all >/dev/null
    javac -d "$OUT" "$HERE/Checkout.java"
    # short names on screen: $PWD/lib<agent>.<ext> inside $OUT
    ln -sf "$TTY_JFR" "$TTY_WS" "$SANITIZER" "$OUT/"
    echo "built agents and $OUT/Checkout.class"
}

# Start Checkout in the background (extra JVM flags in "$@"), wait for READY.
start_checkout() {
    java "$@" -cp "$OUT" Checkout wait >"$OUT/app.log" 2>&1 &
    PID=$!
    for _ in $(seq 1 100); do grep -q READY "$OUT/app.log" && break; sleep 0.1; done
    grep -q READY "$OUT/app.log" || { cat "$OUT/app.log"; exit 1; }
    # hide the per-slot [hotpatch] diagnostics, keep the agent's status line
    grep -v -E '^\[hotpatch\] (find_vtable_slot|VtablePatch)' "$OUT/app.log"
}
stop_checkout() { kill "$PID" 2>/dev/null; wait "$PID" 2>/dev/null || true; }

demo_tty() {
    cd "$OUT"
    say "tty-capture: HotSpot's tty output (PrintCompilation) + -Xlog, as JFR events"
    step java -agentpath:\$PWD/libtty_jfr.$EXT=capture_ul \
        -XX:StartFlightRecording=filename=demo.jfr \
        -XX:+PrintCompilation -Xlog:gc \
        -cp . Checkout run "| grep Checkout::"

    say "PrintCompilation lines are now JFR events ..."
    step jfr print --events me.bechberger.TtyLog demo.jfr \
        "| grep -B3 -A2 'Checkout::price' | head -12"

    say "... and so is -Xlog:gc, with its level and tags"
    step jfr print --events me.bechberger.TtyLog demo.jfr \
        "| grep -B1 -A3 'area = \"gc\"' | head -10"
}

demo_ws() {
    cd "$OUT"
    say "tty-capture: the same stream live in the browser — open http://127.0.0.1:7655"
    step java -agentpath:\$PWD/libtty_ws.$EXT=port=7655 -XX:+PrintCompilation -cp . Checkout wait
}

demo_heap() {
    cd "$OUT"
    rm -f plain.hprof sanitized.hprof
    say "heap dump WITHOUT the agent"
    printf '%s$ java -cp . Checkout wait &%s\n' "$cyan" "$reset"
    start_checkout
    step jcmd "$PID" GC.heap_dump "$OUT/plain.hprof" "| tail -1"
    stop_checkout
    step grep -a -o "$CARD" plain.hprof "| head -1"

    say "heap dump WITH heap-dumper-sanitizer (loaded at startup, dump as usual)"
    printf '%s$ java -agentpath:$PWD/libheap_dumper_sanitizer.%s -cp . Checkout wait &%s\n' "$cyan" "$EXT" "$reset"
    start_checkout -agentpath:"$OUT/libheap_dumper_sanitizer.$EXT"
    step jcmd "$PID" GC.heap_dump "$OUT/sanitized.hprof" "| tail -1"
    stop_checkout
    step grep -a -o "$CARD" sanitized.hprof "|| echo '(not found)'"

    say "still a valid HPROF file: same objects, array data zeroed"
    step verify_hprof.py sanitized.hprof --secret "$CARD"
    step ls -lh plain.hprof sanitized.hprof "| awk '{print \$5, \$NF}'"
}

verify_hprof.py() { python3 "$VERIFY" "$@"; }

mkdir -p "$OUT"
case "${1:-all}" in
    build) build ;;
    tty)   demo_tty ;;
    ws)    demo_ws ;;
    heap)  demo_heap ;;
    all)   demo_tty; demo_heap ;;
    *) echo "usage: $0 [build|tty|heap|ws|all]" >&2; exit 2 ;;
esac
