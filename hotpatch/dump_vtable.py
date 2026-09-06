#!/usr/bin/env python3
"""
dump_vtable.py — inspect C++ vtable slots in a Mach-O dylib

Usage:
  dump_vtable.py [OPTIONS] LIBJVM CLASS_OR_SYM [N_SLOTS]

  CLASS_OR_SYM  Either a plain C++ class name ("VM_Operation", "JavaThread")
                or a mangled vtable symbol ("__ZTV12VM_Operation").
                Use --search to list matching class names instead of dumping.

  N_SLOTS       Number of slots to print (default: 40).

Options:
  -s, --search  Search for class names matching CLASS_OR_SYM (substring).
                Prints matching mangled vtable symbols with demangled names.
  -h, --help    Show this message.

Quick LIBJVM path:
  LIBJVM=$(java -XshowSettings:all -version 2>&1 \\
           | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib

Examples:
  # Dump vtable of VM_Operation (auto-encodes "VM_Operation" → __ZTV12VM_Operation)
  dump_vtable.py "$LIBJVM" VM_Operation 12

  # Dump with explicit mangled symbol
  dump_vtable.py "$LIBJVM" __ZTV10JavaThread 30

  # Search for all classes whose name contains "Thread"
  dump_vtable.py --search "$LIBJVM" Thread

  # Search for all GC-related vtables
  dump_vtable.py --search "$LIBJVM" GC
"""
import sys
import struct as st
import subprocess
import re

# ── CLI parsing ────────────────────────────────────────────────────────────────

args = sys.argv[1:]
if not args or "-h" in args or "--help" in args:
    sys.exit(__doc__)

search_mode = False
if args[0] in ("-s", "--search"):
    search_mode = True
    args = args[1:]

if len(args) < 2:
    sys.exit(__doc__)

LIBJVM      = args[0]
CLASS_ARG   = args[1]
N_SLOTS     = int(args[2]) if len(args) > 2 else 40

# ── Shared: build nm symbol table ─────────────────────────────────────────────

print(f"[reading symbols from {LIBJVM} …]", file=sys.stderr, flush=True)
raw_nm = subprocess.check_output(["nm", "-U", LIBJVM]).decode()

addr_to_mangled: dict[int, str] = {}
mangled_to_addr: dict[str, int] = {}
for line in raw_nm.splitlines():
    parts = line.split()
    if len(parts) == 3:
        try:
            a = int(parts[0], 16)
            addr_to_mangled[a] = parts[2]
            mangled_to_addr[parts[2]] = a
        except ValueError:
            pass

# Collect all vtable symbols (exclude construction vtables __ZTVN)
vtable_syms: list[str] = [
    s for s in mangled_to_addr
    if s.startswith("__ZTV") and not s.startswith("__ZTVN")
]

# ── Demangle everything we need ────────────────────────────────────────────────

def demangle(syms: list[str]) -> dict[str, str]:
    """Batch-demangle a list of mangled symbols, return mangled→demangled dict."""
    if not syms:
        return {}
    out = subprocess.check_output(
        "c++filt", input="\n".join(syms), text=True
    ).splitlines()
    return dict(zip(syms, out))

# ── Search mode ────────────────────────────────────────────────────────────────

if search_mode:
    pattern = CLASS_ARG.lower()
    dem_vtv = demangle(vtable_syms)
    matches = [
        (s, dem_vtv.get(s, s))
        for s in sorted(vtable_syms)
        if pattern in dem_vtv.get(s, s).lower() or pattern in s.lower()
    ]
    if not matches:
        print(f"No vtable symbols matching '{CLASS_ARG}'")
        sys.exit(0)
    print(f"Vtable symbols matching '{CLASS_ARG}'  ({len(matches)} found):\n")
    w = max(len(m) for m, _ in matches)
    for mangled, dem in matches:
        print(f"  {mangled:{w}}  →  {dem}")
    sys.exit(0)

# ── Resolve CLASS_ARG → mangled vtable symbol ──────────────────────────────────

if CLASS_ARG.startswith("__ZTV"):
    VTV_SYM = CLASS_ARG
else:
    # Encode plain name: __ZTV<len><name>
    VTV_SYM = f"__ZTV{len(CLASS_ARG)}{CLASS_ARG}"
    if VTV_SYM not in mangled_to_addr:
        # Try substring search and suggest candidates
        dem_vtv = demangle(vtable_syms)
        candidates = [
            (s, dem_vtv.get(s, s))
            for s in vtable_syms
            if CLASS_ARG.lower() in dem_vtv.get(s, s).lower()
        ]
        if candidates:
            print(f"Symbol '{VTV_SYM}' not found. Did you mean one of:")
            for s, d in candidates[:10]:
                print(f"  {s}  ({d})")
            print(f"\nRe-run with the exact mangled symbol, or use --search.")
        else:
            print(f"Symbol '{VTV_SYM}' not found and no fuzzy matches for '{CLASS_ARG}'.")
            print("Use --search to explore available vtable symbols.")
        sys.exit(1)

vtv_addr = mangled_to_addr[VTV_SYM]

# ── Parse Mach-O — locate __DATA_CONST segment ────────────────────────────────

with open(LIBJVM, "rb") as f:
    data = f.read()

if st.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
    sys.exit("not a 64-bit little-endian Mach-O (expected magic 0xFEEDFACF)")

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
    sys.exit("__DATA_CONST segment not found in Mach-O")

# ── Demangle method symbols for the slots we'll print ─────────────────────────

method_syms = [v for v in addr_to_mangled.values()
               if v.startswith("__ZN") or v.startswith("__ZNK")]
mangled_to_dem = demangle(method_syms)

# ── Dump vtable slots ──────────────────────────────────────────────────────────
#
# Itanium ABI vtable layout at the _ZTV symbol address:
#
#   [+0]  offset-to-top   (8 bytes, usually 0 for the primary base)
#   [+8]  _ZTI pointer    (8 bytes, points to the TypeInfo / RTTI object)
#   [+16] vfunc[0]        ← every object's vptr points HERE  (slot 0)
#   [+24] vfunc[1]        (slot 1)
#   ...
#
# So vptr_base = vtable_symbol_address + 16.
# Slot N is at vptr_base + N * 8.

file_off  = vtv_addr - seg_vmaddr + seg_fileoff
vptr_base = file_off + 16

dem_vtv_name = demangle([VTV_SYM]).get(VTV_SYM, VTV_SYM)
print(f"\n{VTV_SYM}  ({dem_vtv_name})")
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
    elif fn_addr == 0:
        label = "(pure virtual)"
    else:
        label = f"(unknown 0x{fn_addr:016x})"
    print(f"{slot:>4}  0x{fn_addr:016x}  {label}")
