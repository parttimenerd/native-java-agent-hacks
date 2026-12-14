#!/usr/bin/env python3
"""verify_hprof.py — independent checker for heap dumps written with the
heap-dumper-sanitizer agent.

It walks the whole HPROF file (plain or gzip, as written by
`jcmd GC.heap_dump [-gz=N]`, `HotSpotDiagnosticMXBean.dumpHeap`, `jmap` or
`-XX:+HeapDumpOnOutOfMemoryError`) record by record, and reports:

  * whether the file is structurally valid HPROF (every record and heap-dump
    sub-record parses, the stream ends with HEAP_DUMP_END at EOF),
  * how many PRIM_ARRAY_DUMP records exist and how many still hold non-zero
    element bytes (must be 0 for a sanitized dump),
  * whether the 0xDE "HPROF-REDACT" marker record is present,
  * optionally, whether given secret strings still occur anywhere in the
    file (Latin-1, UTF-16LE/BE and UTF-8 encodings are searched).

Usage:
    python3 verify_hprof.py DUMP.hprof[.gz] [--secret TEXT ...] [--json]

Exit status: 0 = valid and sanitized (and no --secret found), 1 = not
sanitized / secret found, 2 = not parseable as HPROF.

The module is also imported by the pytest suite (tests/agents/
test_heap_dumper_sanitizer.py); `parse_hprof()` is its entry point.
"""
import argparse
import gzip
import json
import struct
import sys

HPROF_MAGIC = b"JAVA PROFILE 1.0.2\0"
MARKER_RECORD = bytes.fromhex("DE000000000000000E4850524f462d5245444143540100")

# HPROF basic-type codes → value size in bytes (2 = object reference: id_size)
_BASIC_SIZES = {4: 1, 5: 2, 6: 4, 7: 8, 8: 1, 9: 2, 10: 4, 11: 8}
_BASIC_NAMES = {2: "object", 4: "boolean", 5: "char", 6: "float", 7: "double",
                8: "byte", 9: "short", 10: "int", 11: "long"}
_STRUCT_FMT = {4: ">?", 5: ">H", 6: ">f", 7: ">d", 8: ">b", 9: ">h", 10: ">i", 11: ">q"}

# Top-level record tags
TAG_UTF8, TAG_LOAD_CLASS = 0x01, 0x02
TAG_HEAP_DUMP, TAG_HEAP_DUMP_SEGMENT, TAG_HEAP_DUMP_END = 0x0C, 0x1C, 0x2C
TAG_REDACT_MARKER = 0xDE
_KNOWN_TOP_TAGS = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x0A, 0x0B, 0x0C,
                   0x0D, 0x0E, 0x1C, 0x2C, 0xDE}


class HprofError(Exception):
    """The input is not structurally valid HPROF."""


class HprofReport:
    def __init__(self):
        self.compressed = False
        self.id_size = 0
        self.size = 0                 # bytes of (decompressed) HPROF
        self.records = 0              # top-level records
        self.end_record_at_eof = False
        self.marker_present = False
        self.prim_arrays = 0
        self.prim_array_bytes = 0
        self.dirty_prim_arrays = 0    # arrays with any non-zero element byte
        self.dirty_prim_array_bytes = 0
        self.dirty_by_type = {}       # element type name → dirty array count
        self.instances = 0
        self.obj_arrays = 0
        self.class_dumps = 0
        self.strings = {}             # UTF8 id → str
        self.class_names = {}         # class object id → class name
        self.class_fields = {}        # class id → (super id, [(name id, type)])
        self._instances_by_class = {}  # class id → [field bytes]
        self.secrets_found = {}       # secret → bool

    @property
    def sanitized(self):
        return self.prim_arrays > 0 and self.dirty_prim_arrays == 0

    def instance_fields(self, class_name):
        """Decode the instance fields of every instance of `class_name`
        (binary name, e.g. 'Holder' or 'java/lang/String'). Returns a list of
        {field_name: value} dicts; object references are ints (object ids)."""
        cls_ids = [cid for cid, n in self.class_names.items()
                   if n == class_name.replace(".", "/")]
        result = []
        for cid in cls_ids:
            layout = []  # (name, type) in dump order: class first, then supers
            c = cid
            while c and c in self.class_fields:
                sup, fields = self.class_fields[c]
                layout += [(self.strings.get(nid, f"#{nid}"), t) for nid, t in fields]
                c = sup
            for data in self._instances_by_class.get(cid, []):
                values, off = {}, 0
                for name, t in layout:
                    if t == 2:
                        values[name] = int.from_bytes(data[off:off + self.id_size], "big")
                        off += self.id_size
                    else:
                        sz = _BASIC_SIZES[t]
                        values[name] = struct.unpack(_STRUCT_FMT[t], data[off:off + sz])[0]
                        off += sz
                result.append(values)
        return result

    def as_dict(self):
        return {
            "compressed": self.compressed, "id_size": self.id_size, "size": self.size,
            "records": self.records, "end_record_at_eof": self.end_record_at_eof,
            "marker_present": self.marker_present, "prim_arrays": self.prim_arrays,
            "prim_array_bytes": self.prim_array_bytes,
            "dirty_prim_arrays": self.dirty_prim_arrays,
            "dirty_prim_array_bytes": self.dirty_prim_array_bytes,
            "dirty_by_type": self.dirty_by_type, "instances": self.instances,
            "obj_arrays": self.obj_arrays, "class_dumps": self.class_dumps,
            "sanitized": self.sanitized, "secrets_found": self.secrets_found,
        }


def read_dump(path):
    """Return (bytes, compressed) for a plain or gzip heap dump."""
    with open(path, "rb") as f:
        head = f.read(2)
    if head == b"\x1f\x8b":
        with gzip.open(path, "rb") as f:
            return f.read(), True
    with open(path, "rb") as f:
        return f.read(), False


def _secret_encodings(secret):
    encs = {secret.encode("utf-8"), secret.encode("utf-16-le"), secret.encode("utf-16-be")}
    try:
        encs.add(secret.encode("latin-1"))
    except UnicodeEncodeError:
        pass
    return encs


def parse_hprof(path, secrets=(), keep_instances_of=()):
    """Parse a heap dump. `keep_instances_of` lists class names whose instance
    field bytes are retained for HprofReport.instance_fields()."""
    data, compressed = read_dump(path)
    r = HprofReport()
    r.compressed, r.size = compressed, len(data)
    for s in secrets:
        r.secrets_found[s] = any(e in data for e in _secret_encodings(s))
    if not data.startswith(HPROF_MAGIC):
        raise HprofError("missing 'JAVA PROFILE 1.0.2' header")
    p = len(HPROF_MAGIC)
    if p + 12 > len(data):
        raise HprofError("truncated file header")
    r.id_size = struct.unpack_from(">I", data, p)[0]
    if r.id_size not in (4, 8):
        raise HprofError(f"unsupported id size {r.id_size}")
    p += 12
    idfmt = ">I" if r.id_size == 4 else ">Q"
    ids = r.id_size
    wanted = {n.replace(".", "/") for n in keep_instances_of}
    pending_instances = []  # (class id, field bytes) until class names are known

    def rid(off):
        return struct.unpack_from(idfmt, data, off)[0]

    n = len(data)
    while p < n:
        if p + 9 > n:
            raise HprofError(f"truncated record header at {p}")
        tag = data[p]
        length = struct.unpack_from(">I", data, p + 5)[0]
        body, end = p + 9, p + 9 + length
        if tag not in _KNOWN_TOP_TAGS:
            raise HprofError(f"unknown top-level tag 0x{tag:02x} at {p}")
        if end > n:
            raise HprofError(f"record 0x{tag:02x} at {p} runs past EOF")
        r.records += 1
        if tag == TAG_UTF8:
            r.strings[rid(body)] = data[body + ids:end].decode("utf-8", "replace")
        elif tag == TAG_LOAD_CLASS:
            class_id = rid(body + 4)
            name_id = rid(body + 8 + ids)
            r.class_names[class_id] = name_id  # resolved to str below
        elif tag == TAG_REDACT_MARKER:
            r.marker_present = r.marker_present or data[p:end] == MARKER_RECORD
        elif tag in (TAG_HEAP_DUMP, TAG_HEAP_DUMP_SEGMENT):
            _parse_heap_segment(data, body, end, ids, rid, r, pending_instances,
                                bool(wanted))
        elif tag == TAG_HEAP_DUMP_END:
            r.end_record_at_eof = end == n
        p = end
    r.class_names = {cid: r.strings.get(nid, f"#{nid}") for cid, nid in r.class_names.items()}
    for cid, fbytes in pending_instances:
        if r.class_names.get(cid) in wanted:
            r._instances_by_class.setdefault(cid, []).append(fbytes)
    return r


def _parse_heap_segment(data, p, end, ids, rid, r, pending_instances, keep):
    root_sizes = {0xFF: ids, 0x01: 2 * ids, 0x02: ids + 8, 0x03: ids + 8, 0x04: ids + 4,
                  0x05: ids, 0x06: ids + 4, 0x07: ids, 0x08: ids + 8}
    while p < end:
        sub = data[p]
        p += 1
        if sub in root_sizes:
            p += root_sizes[sub]
        elif sub == 0x20:  # CLASS_DUMP
            class_id = rid(p)
            super_id = rid(p + 4 + ids)
            p += 7 * ids + 8
            (cp,) = struct.unpack_from(">H", data, p)
            p += 2
            for _ in range(cp):
                t = data[p + 2]
                p += 3 + (ids if t == 2 else _BASIC_SIZES[t])
            (ns,) = struct.unpack_from(">H", data, p)
            p += 2
            for _ in range(ns):
                t = data[p + ids]
                p += ids + 1 + (ids if t == 2 else _BASIC_SIZES[t])
            (ni,) = struct.unpack_from(">H", data, p)
            p += 2
            fields = []
            for _ in range(ni):
                fields.append((rid(p), data[p + ids]))
                p += ids + 1
            r.class_fields[class_id] = (super_id, fields)
            r.class_dumps += 1
        elif sub == 0x21:  # INSTANCE_DUMP
            class_id = rid(p + ids + 4)
            (flen,) = struct.unpack_from(">I", data, p + 2 * ids + 4)
            fstart = p + 2 * ids + 8
            if keep:
                pending_instances.append((class_id, data[fstart:fstart + flen]))
            p = fstart + flen
            r.instances += 1
        elif sub == 0x22:  # OBJ_ARRAY_DUMP
            (count,) = struct.unpack_from(">I", data, p + ids + 4)
            p += ids + 8 + ids + count * ids
            r.obj_arrays += 1
        elif sub == 0x23:  # PRIM_ARRAY_DUMP
            (count,) = struct.unpack_from(">I", data, p + ids + 4)
            etype = data[p + ids + 8]
            if etype not in _BASIC_SIZES:
                raise HprofError(f"bad prim-array element type {etype} at {p}")
            start = p + ids + 9
            nbytes = count * _BASIC_SIZES[etype]
            stop = start + nbytes
            r.prim_arrays += 1
            r.prim_array_bytes += nbytes
            zeros = data.count(0, start, stop)
            if zeros != nbytes:
                r.dirty_prim_arrays += 1
                r.dirty_prim_array_bytes += nbytes - zeros
                tn = _BASIC_NAMES[etype]
                r.dirty_by_type[tn] = r.dirty_by_type.get(tn, 0) + 1
            p = stop
        else:
            raise HprofError(f"unknown heap-dump sub-record 0x{sub:02x} at {p - 1}")
        if p > end:
            raise HprofError(f"sub-record 0x{sub:02x} overruns its segment")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dump", help="heap dump (.hprof or gzip)")
    ap.add_argument("--secret", action="append", default=[],
                    help="string that must NOT occur in the dump (repeatable)")
    ap.add_argument("--json", action="store_true", help="print the report as JSON")
    args = ap.parse_args(argv)
    try:
        r = parse_hprof(args.dump, args.secret)
    except (HprofError, struct.error, KeyError, IndexError) as e:
        print(f"NOT-HPROF: {e}")
        return 2
    leaked = [s for s, found in r.secrets_found.items() if found]
    if args.json:
        print(json.dumps(r.as_dict(), indent=2))
    else:
        print(f"file:            {args.dump} ({'gzip' if r.compressed else 'plain'}, "
              f"{r.size} bytes HPROF)")
        print(f"structure:       {r.records} records, HEAP_DUMP_END at EOF: "
              f"{r.end_record_at_eof}")
        print(f"prim arrays:     {r.prim_arrays} ({r.prim_array_bytes} element bytes)")
        by_type = f" {r.dirty_by_type}" if r.dirty_by_type else ""
        print(f"non-zero arrays: {r.dirty_prim_arrays}{by_type}")
        print(f"redact marker:   {r.marker_present}")
        for s in args.secret:
            print(f"secret {s!r}: {'FOUND' if r.secrets_found[s] else 'absent'}")
        print("SANITIZED" if r.sanitized and not leaked else "NOT SANITIZED")
    if not r.end_record_at_eof:
        return 2
    return 0 if r.sanitized and not leaked else 1


if __name__ == "__main__":
    sys.exit(main())
