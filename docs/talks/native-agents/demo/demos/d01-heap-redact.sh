# demos/d01-heap-redact.sh: sourced by ../demo.sh. Secrets in a heap dump, before and after heap-dumper-sanitizer.
DESC="heap-dumper-sanitizer: secrets redacted from a heap dump"

# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 2+${#1}/30}")"; return 0; }

# start SecretShop in the background; its stdin is a fifo we keep open (closing fd 3 stops the app)
d01_start() {
  rm -f "$W/in"; mkfifo "$W/in"; exec 3<>"$W/in"
  (cd "$ROOT" && eval "java $1 -cp \$HDS SecretShop < $W/in > $W/app.log 2>&1 3>&- &")
  local i; for i in $(seq 100); do grep -q READY "$W/app.log" 2>/dev/null && return 0; sleep 0.1; done
  echo "SecretShop did not start"; return 1
}
d01_stop() { exec 3>&-; local i; for i in $(seq 50); do pgrep -f "[S]ecretShop" >/dev/null || return 0; sleep 0.1; done; pkill -f "[S]ecretShop"; return 0; }

demo_run() {
  local ext=dylib; [[ "$(uname)" == Linux ]] && ext=so
  export W=/tmp/demo-d01 HDS=experiments/heap-dumper-sanitizer/build
  export AGENT=$HDS/libheap_dumper_sanitizer.$ext
  export PAT='4111-1111|hunter[0-9]|sk_live_[0-9a-f]'
  rm -rf "$W"; mkdir -p "$W"

  header "Before: no agent"
  say "SecretShop holds card numbers, passwords and API keys in memory (built at run time)"
  d01_start ""
  run 'head -3 $W/app.log'
  say "someone takes a heap dump (jcmd, jmap, OOM dump ...) and greps it"
  run 'jcmd SecretShop GC.heap_dump $W/plain.hprof'
  run 'strings $W/plain.hprof | grep -E "$PAT" | head -6' 1
  d01_stop

  header "After: -agentpath:libheap_dumper_sanitizer"
  say "same app, same jcmd, one more JVM flag"
  d01_start '-agentpath:$AGENT=quiet'
  say "the app still holds all its secrets"
  run 'head -2 $W/app.log'
  run 'jcmd SecretShop GC.heap_dump $W/safe.hprof'
  run 'strings $W/safe.hprof | grep -c -E "$PAT"' 1
  say "the dump is still a valid HPROF file: only primitive-array contents were zeroed"
  run 'python3 $HDS/../verify_hprof.py $W/safe.hprof --secret 4111-1111-1111-1111 --secret hunter2' 2
  d01_stop
  rm -rf "$W"
}
