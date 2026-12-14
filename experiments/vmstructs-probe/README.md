# vmstructs-probe

Tiny read-only helper agent that enumerates `gHotSpotVMStructs` entries inside
the JVM process and prints every entry whose type or field name contains one
of a comma-separated list of substrings (case-insensitive).

Purpose: unblock offset-free investigation of private HotSpot structs while
staying within repo rule 5 (struct offsets come from `gHotSpotVMStructs` at
runtime, never hard-coded).

## Usage

```sh
make -C experiments/vmstructs-probe all
java -agentpath:$PWD/experiments/vmstructs-probe/build/libvmstructs_probe.dylib=Method,_entry -version
```

Output (stderr), one line per match plus a summary:

```
[hotpatch] vmstructs-probe: filter=Method,_entry
VMSTRUCT Method::_i2i_entry offset=56
VMSTRUCT Method::_from_interpreted_entry offset=80
...
[hotpatch] vmstructs-probe: matches=84
```

- No options, an empty option string or only a log keyword (`quiet`,
  `verbose`, `trace`) uses the default filter
  `HeapDump,DCmd,file,path,output,name`.
- At most 16 filter tokens; extra ones are reported and ignored.
- Static fields print `offset=0` (their address lives in a separate column of
  the table that this probe does not print).
- `quiet` suppresses the `[hotpatch]` lines but not the `VMSTRUCT` lines.
- Patches nothing, so there is nothing to revert on VMDeath / unload.

Verified on: SapMachine 25 / OpenJDK 26 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
