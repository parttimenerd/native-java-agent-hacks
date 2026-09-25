#!/usr/bin/env python3
import sys, os, gzip

gz  = sys.argv[1] if len(sys.argv) > 1 else '/tmp/jfr-gz-writer-test.jfr.gz'
raw = sys.argv[2] if len(sys.argv) > 2 else '/tmp/jfr-gz-writer-test.jfr'

raw_exists = os.path.exists(raw) and os.path.getsize(raw) > 512
gz_exists  = os.path.exists(gz) and os.path.getsize(gz) > 0
gz_valid   = False
jfr_magic  = False

if gz_exists:
    try:
        hdr = gzip.open(gz, 'rb').read(4)
        gz_valid  = True
        jfr_magic = hdr[:3] == b'FLR'
    except Exception:
        pass

print('JFR-GZ-WRITER gzExists='  + str(gz_exists).lower())
print('JFR-GZ-WRITER rawExists=' + str(raw_exists).lower())
print('JFR-GZ-WRITER gzValid='   + str(gz_valid).lower())
print('JFR-GZ-WRITER jfrMagic='  + str(jfr_magic).lower())

ok = gz_exists and not raw_exists and gz_valid and jfr_magic
print('PASS: jfr-gz-writer' if ok else 'FAIL: jfr-gz-writer')
sys.exit(0 if ok else 1)
