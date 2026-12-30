# demos/g1-unkillable.sh: sourced by ../demo.sh. A worker thread that interrupt() and async exceptions cannot kill.
DESC="interrupt-suppressor + exception-suppressor: a thread that cannot be killed"

# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 2+${#1}/30}")"; return 0; }
demo_run() {
  local ext=dylib; [[ "$(uname)" == Linux ]] && ext=so
  export IS=interrupt-suppressor/build ES=experiments/exception-suppressor/build EXT=$ext
  header "Plain JVM: interrupt() kills the worker"
  say "Unkillable.java: a worker thread with a heartbeat; main tries to kill it (-Xint: the patch lives in the interpreter)"
  run 'java -Xint -cp $IS Unkillable interrupt'
  header "Plain JVM: an asynchronous exception kills it too"
  say "Thread.stop() is gone in JDK 26; the injector agent throws exceptions at it via JVMTI StopThread"
  run 'java -Xint -agentpath:$ES/libinjector.$EXT -cp $IS Unkillable stop'
  header "interrupt-suppressor: Method* surgery on Thread.interrupt()"
  say "three interrupt() calls, the worker never notices"
  run 'java -Xint -agentpath:$IS/libinterrupt_suppressor.$EXT=quiet -cp $IS Unkillable interrupt' 1
  header "exception-suppressor: vtable patch on the async-exception handshake"
  say "five different exceptions (OOM, SOE, NPE, ...) are dropped before reaching the thread"
  run 'java -Xint -agentpath:$ES/libexception_suppressor.$EXT=quiet -agentpath:$ES/libinjector.$EXT -cp $IS Unkillable stop' 2
}
