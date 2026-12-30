#!/usr/bin/env bash
# Stage demos for the talk "Native Java Agents".
#
#   ./demo.sh <name>        run one demo (demos/<name>.sh): each command is printed big, then you press
#                           Enter to run it (AUTO=1: no waiting, typed out at PACE ms/char; used by record-casts.sh)
#   ./demo.sh --list        names + descriptions (used by zsh completion)
#   ./demo.sh build         build every agent the talk uses (do this before the talk)
#   ./demo.sh setup         build + check the laptop (java 25, clang, asciinema), clean stale dumps
#
# A demo script (demos/<name>.sh) is sourced and defines DESC="one line" and demo_run().
# Helpers for demo_run: header "title", say "comment", run "command" [seconds-to-wait-after].
# Commands run from the repo root, so demos write paths relative to it.
#
# Env: JAVA (java binary), AUTO=1, PACE (typing delay in ms per char, AUTO only; default 25)
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
export ROOT
export JAVA="${JAVA:-java}"
: "${AUTO:=0}" "${PACE:=25}"

# Agents the talk uses (paths relative to the repo root); `build` builds exactly these.
AGENT_DIRS=(
  hotpatch
  experiments/heap-dumper-sanitizer
  experiments/fork-heap-dumper
  tty-capture
  gc-toggle
  experiments/vmstructs-probe
  hello-patch
  thread-hider
  thread-namer
  experiments/instruction-hooks
  techniques/template-interpreter-patch
  npe-stub
  math-live
  interrupt-suppressor
  experiments/exception-suppressor
  safepoint-logger
  experiments/metaspace-grow-shrink-watch
  experiments/memory-pool-faker
)

B=$'\033[1m'; CY=$'\033[1;36m'; GR=$'\033[1;32m'; DIM=$'\033[2m'; R=$'\033[0m'

# --- helpers for demos/*.sh --------------------------------------------------------------
header() { printf '\n%s▶ %s:%s\n' "$CY" "$1" "$R"; }
say()    { printf '%s# %s%s\n' "$DIM" "$*" "$R"; }

# Print the command in big type (one line, "$ " prompt), wait for Enter (or type it out under AUTO), run it.
run() {
  local cmd="$1" after="${2:-0}"
  printf '\n%s$ ' "$GR"
  if [[ "$AUTO" == 1 ]]; then
    local i delay; delay=$(awk "BEGIN{print $PACE/1000}")
    for ((i = 0; i < ${#cmd}; i++)); do printf '%s' "${cmd:i:1}"; sleep "$delay"; done
    printf '%s\n' "$R"; sleep 0.4
  else
    printf '%s%s%s' "$B" "$cmd" "$R"
    read -r -s _ </dev/tty
    printf '\n'
  fi
  (cd "$ROOT" && eval "$cmd")
  local rc=$?
  [[ "$after" != 0 ]] && sleep "$after"
  return $rc
}

# --- commands ------------------------------------------------------------------------------
list_demos() {
  local f n
  for f in "$HERE"/demos/*.sh; do
    n="$(basename "$f" .sh)"
    printf '%s:%s\n' "$n" "$(DESC=; . "$f"; echo "${DESC:-}")"
  done
}

build_all() {
  local d fails=0
  for d in "${AGENT_DIRS[@]}"; do
    printf '%s=== building %s ===%s\n' "$CY" "$d" "$R"
    make -C "$ROOT/$d" all >/dev/null 2>"$HERE/.build.err" || { echo "FAILED: $d"; tail -5 "$HERE/.build.err"; fails=$((fails + 1)); }
  done
  rm -f "$HERE/.build.err"
  (( fails == 0 )) && echo "build: all ${#AGENT_DIRS[@]} agent dirs OK" || { echo "build: $fails failed"; return 1; }
}

setup() {
  local ok=1 t
  for t in "$JAVA" clang++ make python3; do command -v "$t" >/dev/null || { echo "missing: $t"; ok=0; }; done
  command -v asciinema >/dev/null || echo "note: asciinema missing (only needed to re-record casts): brew install asciinema"
  "$JAVA" -version 2>&1 | head -1
  rm -f /tmp/heap-dumper-sanitizer-*.hprof* 2>/dev/null
  (( ok )) || return 1
  build_all
}

usage() {
  echo "usage: ./demo.sh <name> | --list | build | setup"
  echo "demos:"; list_demos | sed 's/^/  /'
}

case "${1:-}" in
  ""|-h|--help) usage ;;
  --list) list_demos ;;
  build) build_all ;;
  setup) setup ;;
  *)
    f="$HERE/demos/$1.sh"
    [[ -f "$f" ]] || { echo "unknown demo: $1"; usage; exit 2; }
    # shellcheck disable=SC1090
    . "$f"
    demo_run
    ;;
esac
