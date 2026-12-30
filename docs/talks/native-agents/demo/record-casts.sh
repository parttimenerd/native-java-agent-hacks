#!/usr/bin/env zsh
# Record the terminal fallbacks for the slides as asciinema casts (one per demo),
# then add chapter markers + strip local paths and host names (cast-markers.py).
#
#   ./record-casts.sh            record all
#   ./record-casts.sh t2 d03     record only casts whose name starts with these prefixes
#   ./record-casts.sh --list     show the casts and their commands
#
# Output: ../public/casts/<name>.cast, played by the <Recording> button on the slides.
# AUTO=1 types the commands out at PACE ms/char (default 25) and doesn't wait for Enter.
# Run `./demo.sh build` first.
cd "${0:A:h}" || exit 1
OUT=../public/casts
mkdir -p $OUT

# name|columns x rows|command
CASTS=(
  "d01-heap-redact|120x32|AUTO=1 ./demo.sh d01-heap-redact"
  "d02-logs-to-jfr|120x32|AUTO=1 ./demo.sh d02-logs-to-jfr"
  "d03-gc-toggle|120x32|AUTO=1 ./demo.sh d03-gc-toggle"
  "t1-vmstructs|120x32|AUTO=1 ./demo.sh t1-vmstructs"
  "t2a-vtable-demo|120x32|AUTO=1 ./demo.sh t2a-vtable-demo"
  "t3-thread-hider|120x32|AUTO=1 ./demo.sh t3-thread-hider"
  "t4-instruction-hooks|120x32|AUTO=1 ./demo.sh t4-instruction-hooks"
  "t5-math-live|120x32|AUTO=1 ./demo.sh t5-math-live"
  "t6-inline-patch|120x32|AUTO=1 ./demo.sh t6-inline-patch"
  "g1-unkillable|120x32|AUTO=1 ./demo.sh g1-unkillable"
  "g2-pool-faker|120x32|AUTO=1 ./demo.sh g2-pool-faker"
)

if [[ $1 == --list ]]; then
  for c in $CASTS; do printf '%-26s %s\n' ${c%%|*} ${c##*|}; done; exit 0
fi
command -v asciinema >/dev/null || { echo "asciinema missing: brew install asciinema"; exit 1; }

wanted() { (( $# == 0 )) && return 0; local n=$1; shift; for p in $@; do [[ $n == $p* ]] && return 0; done; return 1; }

fails=0
for c in $CASTS; do
  name=${c%%|*}; rest=${c#*|}; size=${rest%%|*}; cmd=${rest#*|}
  wanted $name $@ || continue
  t0=$SECONDS
  if asciinema rec --headless --overwrite --window-size $size -q -c "$cmd" $OUT/$name.cast >/dev/null 2>&1; then
    printf '%-26s %3ds  %s\n' $name $((SECONDS-t0)) "$(./cast-markers.py $OUT/$name.cast | sed 's/.*: //')"
  else
    printf '%-26s FAILED (exit %d)\n' $name $?; fails=$((fails+1))
  fi
done
exit $fails
