#!/usr/bin/env python3
"""
dump_vtable.py  LIBJVM  VTABLE_SYM  [N_SLOTS]

Print the demangled method at each vtable slot of a C++ class in a
Mach-O dylib.  Uses nm to build the address→symbol map, then reads the
vtable array directly from the __DATA_CONST segment on disk.

Examples:
  python3 dump_vtable.py /path/to/libjvm.dylib __ZTV12VM_Operation 12
  python3 dump_vtable.py /path/to/libjvm.dylib __ZTV10JavaThread   30

Quick way to get LIBJVM:
  LIBJVM=$(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib
"""
import sys
import struct as st
import subprocess

if len(sys.argv) < 3:
    sys.exit(__doc__)

LIBJVM  = sys.argv[1]
VTV_SYM = sys.argv[2]
N_SLOTS = int(sys.argv[3]) if len(sys.argv) > 3 else 30

# ── 1. Build addr→mangled map from nm ──────────────────────────────────────
raw_nm = subprocess.check_output(["nm", "-U", LIBJVM]).decode()
addr_to_mangled: dict[int, str] = {}
for line in raw_nm.splitlines():
    parts = line.split()
    if len(parts) == 3:
        try:
            addr_to_mangled[int(parts[0], 16)] = parts[2]
        except ValueError:
            pass

# ── 2. Demangle method symbols (batch via stdin to avoid ARG_MAX) ──────────
targets = [v for v in addr_to_mangled.values()
           if v.startswith("__ZN") or v.startswith("__ZNK")]
demangled = subprocess.check_output(
    "c++filt", input="\n".join(targets), text=True
).splitlines()
mangled_to_dem: dict[str, str] = dict(zip(targets, demangled))

# ── 3. Find vtable symbol address ──────────────────────────────────────────
vtv_addr = next(
    (int(l.split()[0], 16)
     for l in raw_nm.splitlines()
     if len(l.split()) == 3 and l.split()[2] == VTV_SYM),
    None,
)
if vtv_addr is None:
    sys.exit(f"symbol not found: {VTV_SYM}")

# ── 4. Parse Mach-O — find __DATA_CONST to convert vmaddr → file offset ────
with open(LIBJVM, "rb") as f:
    data = f.read()

if st.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
    sys.exit("not a 64-bit little-endian Mach-O")

ncmds = st.unpack_from("<I", data, 16)[0]
off = 32  # sizeof(mach_header_64)
seg_vmaddr = seg_fileoff = None
for _ in range(ncmds):
    cmd, cmdsize = st.unpack_from("<II", data, off)
    if cmd == 0x19:  # LC_SEGMENT_64
        segname = data[off + 8: off + 24].rstrip(b"\x00").decode()
        if segname == "__DATA_CONST":
            seg_vmaddr  = st.unpack_from("<Q", data, off + 24)[0]
            seg_fileoff = st.unpack_from("<Q", data, off + 40)[0]
    off += cmdsize

if seg_vmaddr is None:
    sys.exit("__DATA_CONST segment not found")

# ── 5. Dump slots ──────────────────────────────────────────────────────────
# Itanium ABI layout of the vtable symbol:
#   [vtv_addr +  0]  offset-to-top  (8 bytes)
#   [vtv_addr +  8]  RTTI pointer   (8 bytes)
#   [vtv_addr + 16]  vfunc[0]       ← vptr in objects points HERE (slot 0)
#   [vtv_addr + 24]  vfunc[1]       ← slot 1
#   ...

file_off  = vtv_addr - seg_vmaddr + seg_fileoff
vptr_base = file_off + 16  # skip the two-word header

print(f"{VTV_SYM}")
print(f"  nm address  : 0x{vtv_addr:016x}")
print(f"  file offset : 0x{file_off:x}")
print(f"  vptr base   : 0x{vptr_base:x}\n")
print(f"{'Slot':>4}  {'fn addr':>18}  Method")
print("-" * 72)
for slot in range(N_SLOTS):
    foff = vptr_base + slot * 8
    if foff + 8 > len(data):
        break
    fn_addr = st.unpack_from("<Q", data, foff)[0]
    mangled = addr_to_mangled.get(fn_addr, "")
    if mangled:
        label = mangled_to_dem.get(mangled, mangled)
    else:
        label = "(pure virtual)" if fn_addr == 0 else f"0x{fn_addr:016x}"
    print(f"{slot:>4}  0x{fn_addr:016x}  {label}")
