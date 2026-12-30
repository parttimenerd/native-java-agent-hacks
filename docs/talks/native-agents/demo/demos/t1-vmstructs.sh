# demos/t1-vmstructs.sh: sourced by ../demo.sh. vmstructs-probe reads gHotSpotVMStructs at agent load.
DESC="vmstructs-probe: field offsets read from gHotSpotVMStructs (Method::_i2i_entry)"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
demo_run() {
  header "Struct offsets are discovered, never hard-coded"
  say "the JVM publishes its own struct layout in the gHotSpotVMStructs table"
  say "the agent looks up Method::_i2i_entry and Method::_from_interpreted_entry at load time"
  run "java -agentpath:experiments/vmstructs-probe/build/libvmstructs_probe.dylib=quiet,Method::_i2i_entry,Method::_from_interpreted_entry -version 2>&1 | head -3" 2
  say "same table, other fields of Method"
  run "java -agentpath:experiments/vmstructs-probe/build/libvmstructs_probe.dylib=quiet,Method::_access_flags,Method::_code -version 2>&1 | head -2" 3
  say "these offsets are what the Method* surgery demos (math-live) patch into"
}
