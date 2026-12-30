# demos/d03-gc-toggle.sh: sourced by ../demo.sh. Switch the garbage collector off and on at run time (gc-toggle).
DESC="gc-toggle: GC off at runtime, heap fills, GC back on"

# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 2+${#1}/30}")"; return 0; }
demo_run() {
  local ext=dylib; [[ "$(uname)" == Linux ]] && ext=so
  export G=gc-toggle/build
  export FLAGS="-Xms2g -Xmx2g -Xmn40m -XX:+UseG1GC"

  header "GC on, GC off, GC on"
  say "GcToggleDemo allocates 20 MB of garbage per line; the app calls GcToggle.disable() / enable() in between"
  say "fixed heap (-Xms=-Xmx) so G1 never has to grow it; 40 MB young gen so GC on shows a clear sawtooth"
  run 'java $FLAGS -agentpath:$G/libgc_toggle.'$ext'=quiet -cp $G GcToggleDemo' 5
  say "used MB goes up and down, then only up while the GC counter stays at 3, then recovers"

  header "The same run, with -Xlog:gc"
  say "pause lines for the GC-on phases only: none while the GC is off, even for System.gc()"
  run 'java $FLAGS -Xlog:gc -agentpath:$G/libgc_toggle.'$ext'=quiet -cp $G GcToggleDemo | grep -E "^--|Pause|swallowed"' 2
}
