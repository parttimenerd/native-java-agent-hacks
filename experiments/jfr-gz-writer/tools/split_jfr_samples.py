#!/usr/bin/env python3
"""
Split one or more JFR files into fixed-size blocks for zstd dictionary training.

Usage: split_jfr_samples.py <outdir> [extra_jfr_dir ...]

Always includes /tmp/jfr-gz-train.jfr (the freshly-collected quick-bench recording)
and /tmp/jfr-gz-bench-plain.jfr (the full-suite recording) if they exist.
Appends any *.jfr files found recursively in extra directories.
Skips empty files silently.

Output: <outdir>/NNNNNN.bin files, one per block.
"""
import os
import sys
import glob

BLOCK_SIZE = 4096
# Always include bench recordings from /tmp if present (same JVM, diverse workloads)
FIXED_SOURCES = [
    '/tmp/jfr-gz-train.jfr',
    '/tmp/jfr-gz-bench-plain.jfr',
]

def main():
    if len(sys.argv) < 2:
        print(f"usage: {sys.argv[0]} <outdir> [extra_jfr_dir ...]", file=sys.stderr)
        sys.exit(1)

    outdir = sys.argv[1]
    extra_dirs = sys.argv[2:]

    sources = []
    for s in FIXED_SOURCES:
        if os.path.exists(s) and os.path.getsize(s) > 0:
            sources.append(s)

    for d in extra_dirs:
        for path in sorted(glob.glob(os.path.join(d, '**', '*.jfr'), recursive=True)):
            if os.path.getsize(path) > 0:
                sources.append(path)

    if not sources:
        print("ERROR: no JFR sources found", file=sys.stderr)
        sys.exit(1)

    total_bytes = sum(os.path.getsize(s) for s in sources)
    print(f"  sources: {len(sources)} JFR files ({total_bytes // 1024} KB total)")
    for s in sources:
        print(f"    {s} ({os.path.getsize(s) // 1024} KB)")

    n = 0
    for s in sources:
        data = open(s, 'rb').read()
        for i in range(0, len(data), BLOCK_SIZE):
            with open(os.path.join(outdir, f'{n:06d}.bin'), 'wb') as f:
                f.write(data[i:i + BLOCK_SIZE])
            n += 1

    print(f"  {n} samples of {BLOCK_SIZE} B written to {outdir}")

if __name__ == '__main__':
    main()
