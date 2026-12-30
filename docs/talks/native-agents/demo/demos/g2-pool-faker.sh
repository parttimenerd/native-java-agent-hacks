# demos/g2-pool-faker.sh: sourced by ../demo.sh. Vtable patch on G1EdenPool::get_memory_usage.
DESC="memory-pool-faker: JMX reports Eden usage 100x too small"
# when recording (AUTO=1) pause after each comment so the viewer can read it
say() { printf '%s# %s%s\n' "$DIM" "$*" "$R"; [[ "$AUTO" == 1 ]] && sleep "$(awk "BEGIN{print 1.5+${#1}/40}")"; return 0; }
demo_run() {
  local MF=experiments/memory-pool-faker
  local JV="java -XX:+UseG1GC -Xms1g -Xmx1g -Xmn700m"
  header "Lying to the monitoring tools"
  say "PoolWatch allocates 4 MB per step and asks JMX how full G1 Eden is"
  say "without the agent: the real numbers"
  run "$JV -cp $MF/build PoolWatch" 4
  say "same program, with the agent: G1EdenPool::get_memory_usage() vtable slot patched"
  run "$JV -agentpath:$MF/build/libmemory_pool_faker.dylib=quiet -cp $MF/build PoolWatch" 4
  say "allocation is unchanged (same 24 MB); only what JMX reports is divided by 100"
}
