#!/usr/bin/env python3
import re, sys

def parse_bench(path):
    try:
        with open(path) as fh:
            for line in fh:
                m = re.search(r'jfr_bytes=(\d+).*gz_bytes=(\d+)', line)
                if m:
                    return int(m.group(1)), int(m.group(2))
    except FileNotFoundError:
        pass
    return 0, 0

plain_jfr, _        = parse_bench('/tmp/jfr-gz-bench-plain.log')
_,          agent_gz = parse_bench('/tmp/jfr-gz-bench-agent.log')

print(f'  plain .jfr   : {plain_jfr:>12,} bytes  ({plain_jfr/1024/1024:.2f} MB)')
print(f'  agent .jfr.gz: {agent_gz:>12,} bytes  ({agent_gz/1024/1024:.2f} MB)')
if plain_jfr and agent_gz:
    ratio  = agent_gz / plain_jfr * 100
    saving = 100 - ratio
    print(f'  ratio        : {ratio:.1f}%  ({saving:.1f}% saved)')
else:
    print('  WARNING: could not parse one or both sizes')
    for label, path in [('plain', '/tmp/jfr-gz-bench-plain.log'),
                        ('agent', '/tmp/jfr-gz-bench-agent.log')]:
        try:
            print(f'  {label} log tail:', open(path).read()[-300:])
        except FileNotFoundError:
            print(f'  {label} log: not found')
    sys.exit(1)
