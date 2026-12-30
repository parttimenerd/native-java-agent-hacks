# demos/t2a-vtable-demo.sh: sourced by ../demo.sh. Standalone C++ vtable patch (no JVM).
# techniques/vtable-shared-patch/demo.cpp — patches the SHARED Cat vtable slot, so both
# cats (tom, felix) AND one created after the patch all start barking; fido is untouched.
DESC="techniques/vtable-shared-patch: patch the shared Cat vtable so every cat barks (no JVM)"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
demo_run() {
  header "A shared vtable patch in C++ (no JVM involved)"
  say "Cat and Dog both override speak(); tom and felix (Cats) share ONE vtable"
  run "make -C techniques/vtable-shared-patch -s build/demo" 1
  say "patch the Cat vtable's slot 0 ONCE — every cat, even one made AFTER the patch, barks"
  run "clear; techniques/vtable-shared-patch/build/demo" 6
  say "the JVM agents do exactly this to C++ objects inside HotSpot"
}
