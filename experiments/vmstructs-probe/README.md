# vmstructs-probe

Tiny helper experiment that enumerates `gHotSpotVMStructs` entries inside the JVM
process and prints entries whose type or field names match a comma-separated
substring filter.

Purpose: unblock offset-free investigation of private HotSpot structs while
staying within repo rules.

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)