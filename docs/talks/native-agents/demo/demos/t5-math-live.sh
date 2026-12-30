# demos/t5-math-live.sh: sourced by ../demo.sh. Method* surgery on Math.min, REPL driven over a pipe.
DESC="math-live: Method* surgery makes Math.min lie (0, then max), switched over HTTP"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
demo_run() {
  local ML=math-live
  # mode N: POST to the agent's control endpoint (0 normal, 1 always 0, 2 swap with max)
  mode() { curl -s -X POST localhost:7654/control -d "{\"method\":\"setMinMode\",\"arg\":$1}" >/dev/null; }
  # calc EXPR: type one expression into the REPL and give it time to answer
  calc() { echo "$1"; sleep 1.5; }
  header "Changing what Math.min returns, in a running JVM"
  say "a small calculator REPL that calls java.lang.Math; -Xint so every call hits the patched Method*"
  say "calc = type into the REPL; mode N = curl POST /control setMinMode N"
  run "{ sleep 4; calc 'min(3, 7)'; mode 1; calc 'min(3, 7)'; mode 2; calc 'min(3, 7)'; mode 0; calc 'min(3, 7)'; echo exit; } | java -Xint --enable-native-access=ALL-UNNAMED -agentpath:$ML/agent/build/libmath_live.dylib -jar $ML/target/math-live-1.0-jar-with-dependencies.jar 2>&1 | grep -aoE '= [0-9.]+|min mode=[0-9]'" 1
  say "3, then 0 (always zero), 7 (min swapped with max), 3 again: Math.min was never recompiled"
}
