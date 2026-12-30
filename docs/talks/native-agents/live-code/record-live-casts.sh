#!/usr/bin/env zsh
# Record the two live-code appendix slides' fallback casts. Standalone — these
# two demos are deliberately NOT wired into ../demo/demo.sh's dispatcher (see
# the comment at the top of each .cpp), so this mirrors ../demo/record-casts.sh's
# style directly instead of adding dispatcher entries for files that are meant
# to be typed live, not run from a menu.
#
# This file is sourced by asciinema's -c command (to reuse the say/run helpers
# and demo functions) AND run directly to drive asciinema itself. The guard
# below is load-bearing: without it, sourcing this file for its functions would
# also re-run the `asciinema rec` calls at the bottom, which would themselves
# source this file again — infinite recursion (this really happened once while
# writing this script: dozens of nested zsh/asciinema processes).
# zsh sets $0 to this script's own path even when *sourced* (unlike bash, where
# a sourced script inherits the caller's $0) — so "[[ ${0:t} == ... ]]" can NOT
# tell direct-execution and sourcing apart; it matched both and didn't guard
# anything. $zsh_eval_context does distinguish them: it's exactly "toplevel"
# when this file is the one zsh was launched to run, and includes "file" when
# it's been sourced into another context.
cd "${0:A:h}" || exit 1

GR=$'\033[1;32m'; DIM=$'\033[2m'; R=$'\033[0m'
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; sleep 1.2; }
run() { printf '\n%s$ %s%s\n' "$GR" "$1" "$R"; sleep 0.5; eval "$1"; sleep 0.6; }

vtable_demo() {
  say "the live-coded version — single platform, one vm_protect call"
  run "clang++ -std=c++17 -O1 vtable-live.cpp -o vtable-live"
  run "./vtable-live"
}

find_symbol_demo() {
  say "the live-coded version — macOS/Mach-O only, looks up sprintf"
  run "clang++ -std=c++17 -O1 find-symbol-live.cpp -o find-symbol-live"
  run "./find-symbol-live"
}

if [[ "${(j:,:)zsh_eval_context}" == "toplevel" ]]; then
  OUT=../public/casts
  mkdir -p $OUT
  command -v asciinema >/dev/null || { echo "asciinema missing: brew install asciinema"; exit 1; }

  asciinema rec --headless --overwrite --window-size 120x24 -q \
    -c "zsh -c 'source record-live-casts.sh; vtable_demo'" $OUT/live-vtable.cast
  ../demo/cast-markers.py $OUT/live-vtable.cast >/dev/null

  asciinema rec --headless --overwrite --window-size 120x24 -q \
    -c "zsh -c 'source record-live-casts.sh; find_symbol_demo'" $OUT/live-find-symbol.cast
  ../demo/cast-markers.py $OUT/live-find-symbol.cast >/dev/null

  echo "recorded: live-vtable.cast, live-find-symbol.cast"
fi
