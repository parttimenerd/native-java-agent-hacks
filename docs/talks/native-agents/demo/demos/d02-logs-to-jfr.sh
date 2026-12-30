# demos/d02-logs-to-jfr.sh: sourced by ../demo.sh. -Xlog:gc and PrintCompilation text becomes JFR events (tty_jfr).
DESC="tty-capture (tty_jfr): JDK logging output into JFR events"

# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 2+${#1}/30}")"; return 0; }
demo_run() {
  local ext=dylib; [[ "$(uname)" == Linux ]] && ext=so
  export W=/tmp/demo-d02 T=tty-capture/build
  rm -rf "$W"; mkdir -p "$W"

  header "Before: the JVM talks to the console"
  say "TtyDemo: two System.gc(), a hot loop (JIT), one more System.gc(). Text logs: -Xlog:gc, PrintCompilation"
  run 'java -cp $T -Xlog:gc -XX:+PrintCompilation TtyDemo 2>&1 | grep -E "Pause|TtyDemo::" | head -4' 1

  header "tty_jfr: every log line becomes a JFR event"
  say "same flags, plus the agent and a JFR recording; the console goes quiet"
  run 'java -cp $T -agentpath:$T/libtty_jfr.$ext=quiet,capture_ul,skip_original_write -XX:StartFlightRecording=filename=$W/tty.jfr -Xlog:disable -Xlog:gc -XX:+PrintCompilation TtyDemo 2>&1 | grep -v "^[0-9]"' 1

  header "Read it back with the jfr tool"
  say "one me.bechberger.TtyLog event per log line"
  run 'jfr summary $W/tty.jfr | grep -E "Event Type|TtyLog"'
  say "GC pauses ..."
  run 'jfr print --events me.bechberger.TtyLog $W/tty.jfr | grep message | grep "Pause" | head -4' 1
  say "... and JIT compilations, from the same stream"
  run 'jfr print --events me.bechberger.TtyLog $W/tty.jfr | grep message | grep "TtyDemo::" | head -3' 2
  rm -rf "$W"
}
