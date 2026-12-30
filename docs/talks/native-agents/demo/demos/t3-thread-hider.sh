# demos/t3-thread-hider.sh: sourced by ../demo.sh. Per-instance vtable patch: a thread hidden from thread dumps.
DESC="thread-hider: a running thread that Thread.dump_to_file cannot see"

# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 2+${#1}/30}")"; return 0; }

# start HiderWorker in the background; its stdin is a fifo we keep open (closing fd 3 ends it)
t3_start() {
  rm -f "$W/in"; mkfifo "$W/in"; exec 3<>"$W/in"
  (cd "$ROOT" && eval "java $1 -cp \$HB HiderWorker < $W/in > $W/app.log 2>&1 3>&- &")
  local i; for i in $(seq 100); do grep -q READY "$W/app.log" 2>/dev/null && return 0; sleep 0.1; done
  echo "HiderWorker did not start"; return 1
}
t3_stop() { exec 3>&-; local i; for i in $(seq 50); do pgrep -f "[H]iderWorker" >/dev/null || return 0; sleep 0.1; done; pkill -f "[H]iderWorker"; return 0; }

demo_run() {
  local ext=dylib; [[ "$(uname)" == Linux ]] && ext=so
  export W=/tmp/demo-t3 HB=thread-hider/build
  rm -rf "$W"; mkdir -p "$W"

  header "Before: a plain JVM"
  say "HiderWorker runs a thread named secret-worker; a thread dump lists it"
  t3_start ""
  run 'jcmd HiderWorker Thread.dump_to_file -format=text $W/before.txt >/dev/null; grep -c secret-worker $W/before.txt'
  t3_stop

  header "After: thread-hider, targeting the thread by name"
  say "one agent option: the thread's own vtable is swapped for a copy whose is_hidden_from_external_view() says true"
  t3_start '-agentpath:$HB/libthread_hider.'$ext'=secret-worker'
  run 'jcmd HiderWorker Thread.dump_to_file -format=text $W/after.txt >/dev/null; grep -c secret-worker $W/after.txt' 1
  say "gone from the dump, but the thread is still running. The honest part:"
  run 'jcmd HiderWorker Thread.print | grep secret-worker | cut -c1-110' 1
  say "Thread.print walks the raw thread list and still sees it. Hidden from JVMTI/MXBean-style APIs, not from every tool."
  say "only that one thread's vtable was touched; everything else is unchanged"
  t3_stop
  rm -rf "$W"
}
