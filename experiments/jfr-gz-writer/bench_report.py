#!/usr/bin/env python3
"""
bench_report.py — summarises jfr-gz-writer benchmark results.

Parses BENCH log lines of the form:
  BENCH mode=<mode> benchmark=<name> jfr_bytes=<N> out_bytes=<N> ms=<N>
"""
import re, sys, os

def parse_log(path):
    """Return (jfr_bytes, out_bytes, ms) from the last BENCH line in the file."""
    jfr, out, ms = 0, 0, 0
    try:
        with open(path) as fh:
            for line in fh:
                if not line.startswith("BENCH "):
                    continue
                m_jfr = re.search(r'jfr_bytes=(\d+)', line)
                m_out = re.search(r'out_bytes=(\d+)', line)
                m_ms  = re.search(r'ms=(\d+)', line)
                if m_jfr: jfr = int(m_jfr.group(1))
                if m_out: out = int(m_out.group(1))
                if m_ms:  ms  = int(m_ms.group(1))
    except FileNotFoundError:
        pass
    return jfr, out, ms

def parse_agent_compress_time(path):
    """Extract total compression time from agent HP_INFO lines (ms, sum over chunks)."""
    total = 0
    try:
        with open(path) as fh:
            for line in fh:
                if 'jfr-gz-writer:' not in line:
                    continue
                m = re.search(r',\s*(\d+)\s*ms,', line)
                if m:
                    total += int(m.group(1))
    except FileNotFoundError:
        pass
    return total

def fmt_mb(n):
    return f"{n/1024/1024:.2f} MB"

def row(label, plain, csize, compress_ms):
    if not csize:
        return f"  {label:<20}  {'NOT RUN':>12}"
    ratio  = csize / plain * 100 if plain else 0
    saving = 100 - ratio
    bar    = '#' * int(saving / 4)
    if compress_ms > 0 and plain > 0:
        speed = f"{plain/1024/1024/(compress_ms/1000):.0f} MB/s"
    else:
        speed = "—"
    return (f"  {label:<20}  {csize:>12,}  {fmt_mb(csize):>9}  "
            f"{ratio:>6.1f}%  {saving:>6.1f}% saved  {speed:>10}  {bar}")

# ── load results ─────────────────────────────────────────────────────────────

plain_jfr, _, plain_ms        = parse_log('/tmp/jfr-gz-bench-plain.log')
_, gz9_out,  gz9_ms            = parse_log('/tmp/jfr-gz-bench-gz9.log')
_, zmax_out, zmax_ms           = parse_log('/tmp/jfr-gz-bench-zstdmax.log')
_, dict_out, dict_ms           = parse_log('/tmp/jfr-gz-bench-dict.log')

# Compression-only time from agent log (subtracts benchmark run time noise).
gz9_ctime  = parse_agent_compress_time('/tmp/jfr-gz-bench-gz9.log')
zmax_ctime = parse_agent_compress_time('/tmp/jfr-gz-bench-zstdmax.log')
dict_ctime = parse_agent_compress_time('/tmp/jfr-gz-bench-dict.log')

has_dict = dict_out > 0

# ── print report ─────────────────────────────────────────────────────────────

print()
print(f"  {'algorithm':<20}  {'compressed':>12}  {'size':>9}  "
      f"{'ratio':>7}  {'saving':>12}  {'cmp speed':>10}")
print(f"  {'-'*20}  {'-'*12}  {'-'*9}  {'-'*7}  {'-'*12}  {'-'*10}")
plain_speed = f"{plain_jfr/1024/1024/(plain_ms/1000):.0f} MB/s" if plain_ms > 0 else "—"
print(f"  {'plain .jfr':<20}  {plain_jfr:>12,}  {fmt_mb(plain_jfr):>9}  {'(baseline)':>7}  {'':12}  {plain_speed}")
print(row("gzip-9",    plain_jfr, gz9_out,  gz9_ctime))
print(row("zstd-max",  plain_jfr, zmax_out, zmax_ctime))
if has_dict:
    print(row("zstd-dict", plain_jfr, dict_out, dict_ctime))
print()

if not plain_jfr or not gz9_out or not zmax_out:
    print("  WARNING: one or more variants missing — check logs in /tmp/jfr-gz-bench-*.log")
    for label, path in [("plain",    "/tmp/jfr-gz-bench-plain.log"),
                        ("gz9",      "/tmp/jfr-gz-bench-gz9.log"),
                        ("zstd-max", "/tmp/jfr-gz-bench-zstdmax.log")]:
        if not os.path.exists(path):
            print(f"    {label}: log not found")
        else:
            tail = open(path).read()[-400:]
            if "BENCH " not in tail:
                print(f"    {label}: no BENCH line — tail:\n{tail}")
    sys.exit(1)
