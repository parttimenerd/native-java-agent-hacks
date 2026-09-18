#!/usr/bin/env python3
"""
Train zstd dictionaries per (JDK version × JFR config) from collected training data,
plus fallback dicts for unknown configs or unknown JDK versions.

Usage: train_dicts_per_config.py <training_data_dir> <dict_package_dir> [dict_size]

Reads jdk{N}_{config}.jfr files from training_data_dir and produces:

  Per-JDK per-config (best compression, requires knowing both):
    jfr-dict-jdk25-profile-latest.zstd

  Per-config, all-JDKs (unknown JDK, known config):
    jfr-dict-profile-latest.zstd

  Per-JDK, all-configs (known JDK, unknown config):
    jfr-dict-jdk25-latest.zstd

  Universal fallback (unknown JDK, unknown config):
    jfr-dict-latest.zstd

All versioned copies use date tags:
    jfr-dict-jdk25-profile-20260918.zstd
"""
import os
import sys
import glob
import subprocess
import shutil
import datetime
import tempfile
from collections import defaultdict

BLOCK_SIZE = 4096
MIN_FILE_SIZE = 65536  # skip files smaller than 64KB (still collecting)


def split_to_blocks(sources, outdir):
    n = 0
    for s in sources:
        data = open(s, 'rb').read()
        for i in range(0, len(data), BLOCK_SIZE):
            with open(os.path.join(outdir, f'{n:06d}.bin'), 'wb') as f:
                f.write(data[i:i + BLOCK_SIZE])
            n += 1
    return n


def train_dict(sample_dir, out_path, dict_size):
    bins = sorted(glob.glob(os.path.join(sample_dir, '*.bin')))
    if not bins:
        print(f"  ERROR: no sample blocks in {sample_dir}", file=sys.stderr)
        return False
    result = subprocess.run(
        ['zstd', '--train', *bins, '--maxdict', str(dict_size), '-o', out_path],
        capture_output=True, text=True
    )
    for line in result.stdout.splitlines() + result.stderr.splitlines():
        if any(kw in line for kw in ('Warning', 'WARNING', 'Save dictionary', 'k=', 'steps=')):
            print(f"  zstd: {line}")
    if result.returncode != 0 and not os.path.exists(out_path):
        print(f"  ERROR: zstd training failed", file=sys.stderr)
        return False
    return True


def emit(sources, pkg_dir, name, today, dict_size, indent=''):
    total_kb = sum(os.path.getsize(s) for s in sources) // 1024
    print(f"{indent}--- {name}  ({len(sources)} files, {total_kb} KB) ---")
    for s in sources:
        print(f"{indent}    {os.path.basename(s)} ({os.path.getsize(s)//1024} KB)")
    with tempfile.TemporaryDirectory(prefix='jfr-train-') as tmp:
        n = split_to_blocks(sources, tmp)
        print(f"{indent}  {n} blocks of {BLOCK_SIZE} B")
        versioned = os.path.join(pkg_dir, f'jfr-dict-{name}-{today}.zstd')
        latest    = os.path.join(pkg_dir, f'jfr-dict-{name}-latest.zstd')
        if train_dict(tmp, versioned, dict_size):
            sz = os.path.getsize(versioned)
            shutil.copy(versioned, latest)
            print(f"{indent}  -> {os.path.basename(versioned)} ({sz//1024} KB)")
            print(f"{indent}  -> {os.path.basename(latest)} (latest copy)")
    print()


def main():
    if len(sys.argv) < 3:
        print(f"usage: {sys.argv[0]} <training_data_dir> <dict_package_dir> [dict_size]",
              file=sys.stderr)
        sys.exit(1)

    data_dir   = sys.argv[1]
    pkg_dir    = sys.argv[2]
    dict_size  = int(sys.argv[3]) if len(sys.argv) > 3 else 524288
    today      = datetime.date.today().strftime('%Y%m%d')

    os.makedirs(pkg_dir, exist_ok=True)

    # Discover all jdk{N}_{config}.jfr files
    all_files = sorted(glob.glob(os.path.join(data_dir, 'jdk*_*.jfr')))
    if not all_files:
        print(f"ERROR: no jdk*_*.jfr files in {data_dir}", file=sys.stderr)
        sys.exit(1)

    # Group into index structures
    by_jdk_config = defaultdict(list)   # (jdk, config) -> [paths]
    by_config     = defaultdict(list)   # config -> [paths]   (all JDKs)
    by_jdk        = defaultdict(list)   # jdk -> [paths]      (all configs)
    all_sources   = []

    for path in all_files:
        if os.path.getsize(path) < MIN_FILE_SIZE:
            print(f"  SKIP {os.path.basename(path)} (too small / still collecting)")
            continue
        base = os.path.basename(path)
        name = base[:-4]
        parts = name.split('_', 1)
        if len(parts) != 2:
            continue
        jdk, config = parts[0], parts[1]
        by_jdk_config[(jdk, config)].append(path)
        by_config[config].append(path)
        by_jdk[jdk].append(path)
        all_sources.append(path)

    if not all_sources:
        print("ERROR: no usable training files found", file=sys.stderr)
        sys.exit(1)

    print(f"=== training per-config zstd dictionaries ===")
    print(f"  data dir:  {data_dir}")
    print(f"  pkg dir:   {pkg_dir}")
    print(f"  dict size: {dict_size // 1024} KB")
    print(f"  JDKs:      {', '.join(sorted(by_jdk))}")
    print(f"  configs:   {', '.join(sorted(by_config))}")
    print()

    # 1. Per-JDK per-config (best possible compression)
    print("=== 1. Per-JDK per-config (best compression) ===")
    for (jdk, config) in sorted(by_jdk_config):
        emit(by_jdk_config[(jdk, config)], pkg_dir, f'{jdk}-{config}', today, dict_size)

    # 2. Per-config, all JDKs (unknown JDK fallback)
    print("=== 2. Per-config, all JDKs (unknown-JDK fallback) ===")
    for config in sorted(by_config):
        emit(by_config[config], pkg_dir, config, today, dict_size)

    # 3. Per-JDK, all configs (unknown-config fallback)
    print("=== 3. Per-JDK, all configs (unknown-config fallback) ===")
    for jdk in sorted(by_jdk):
        emit(by_jdk[jdk], pkg_dir, jdk, today, dict_size)

    # 4. Universal fallback (unknown JDK AND unknown config)
    print("=== 4. Universal fallback (all JDKs, all configs) ===")
    emit(all_sources, pkg_dir, 'universal', today, dict_size)

    print("=== Dictionary package ===")
    for f in sorted(glob.glob(os.path.join(pkg_dir, '*.zstd'))):
        print(f"  {os.path.basename(f):60s}  {os.path.getsize(f)//1024} KB")


if __name__ == '__main__':
    main()
