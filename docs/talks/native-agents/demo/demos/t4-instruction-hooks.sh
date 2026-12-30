# demos/t4-instruction-hooks.sh: sourced by ../demo.sh. Template interpreter dispatch-table patch.
DESC="instruction-hooks: count bytecodes via the template interpreter table, then hook live over HTTP"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
IH_LOG=/tmp/ih-demo.log
IH_PID=/tmp/ih-demo.pid
ih_cleanup() {
  [[ -f "$IH_PID" ]] && kill "$(cat "$IH_PID")" 2>/dev/null
  rm -f "$IH_LOG" "$IH_PID"
}
demo_run() {
  local IH=experiments/instruction-hooks
  trap ih_cleanup EXIT
  header "Hooking bytecodes in the template interpreter"
  say "tiny program: new Demo(), 5 x bump(x) = x + 1 ; run with -Xint"
  run "java -Xint -agentpath:$IH/build/libinstruction_hooks.dylib=quiet -cp $IH/build HookDemo" 2
  say "now live: start an interpreted workload with the control panel on port 7655"
  run "java -Xint -agentpath:$IH/build/libinstruction_hooks.dylib=port=7655 -cp $IH/build InstructionHooks serve >$IH_LOG 2>&1 & echo \$! >$IH_PID; sleep 3; echo started" 0
  say "the panel lists all 234 bytecodes with their counters"
  run "curl -s http://127.0.0.1:7655/instructions | head -c 230; echo ..." 2
  say "hook iadd (the page embeds a token that guards POST requests)"
  run "TOKEN=\$(curl -s http://127.0.0.1:7655/ | grep -o 'token=[0-9a-f]*' | head -1 | cut -d= -f2); curl -s -o /dev/null -w 'HTTP %{http_code}\n' -X POST \"http://127.0.0.1:7655/hook?op=iadd&token=\$TOKEN\"; sleep 2; grep -a instr-hook $IH_LOG | head -3" 1
  say "unhook it: the lines stop"
  run "TOKEN=\$(curl -s http://127.0.0.1:7655/ | grep -o 'token=[0-9a-f]*' | head -1 | cut -d= -f2); curl -s -o /dev/null -w 'HTTP %{http_code}\n' -X POST \"http://127.0.0.1:7655/unhook?op=iadd&token=\$TOKEN\"; sleep 1; a=\$(grep -ac instr-hook $IH_LOG); sleep 3; b=\$(grep -ac instr-hook $IH_LOG); echo \"[instr-hook] lines: \$a, 3 s later: \$b\"" 1
  run "kill \$(cat $IH_PID); sleep 1; rm -f $IH_LOG $IH_PID; echo stopped" 1
  trap - EXIT
}
