# demos/t6-inline-patch.sh: sourced by ../demo.sh. hp::InlinePatch on a non-virtual metaspace function.
DESC="metaspace-grow-shrink-watch: inline trampoline on a static HotSpot function"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
demo_run() {
  local MW=experiments/metaspace-grow-shrink-watch
  header "No vtable, no Method*: an inline trampoline"
  say "the metaspace GC threshold is computed by a plain static function; patch its first instructions"
  say "load 60000 classes with an 8 MB initial threshold, watch every decision"
  run "java -XX:MetaspaceSize=8m -XX:MaxMetaspaceSize=512m -agentpath:$MW/build/libmetaspace_grow_shrink_watch.dylib=verbose -cp $MW/build MetaspaceGswDemo 2>&1 | grep -aE 'grow:|shrink:|decisions' | awk '/grow:/{if(++g>4)next} {print}' | sed -e 's/\\[metaspace-gsw\\] //' -e 's/capacity_until_GC/threshold/'" 3
  say "threshold in bytes: grows to 512 MB, then shrinks back to ~8 MB"
}
