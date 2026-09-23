#!/usr/bin/env python3
"""
sync.py — Sync the hotpatch directory to a remote host and optionally build/test.

Usage:
  ./sync.py HOST                      # rsync sources to HOST
  ./sync.py HOST --build              # sync + build
  ./sync.py HOST --build --test       # sync + build + run standalone tests
  ./sync.py HOST --build --test --all # sync + build + all suites
  ./sync.py HOST --dry-run            # show what would be synced

HOST can be a hostname, user@host, or IP address.
Remote directory is always ~/code/experiments/native-java-agent-hacks/hotpatch/

Examples:
  ./sync.py 100.72.26.21 --build --test
  ./sync.py thinkstation --build --test --all
  ./sync.py 100.72.26.21 --dry-run
"""

import argparse
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REMOTE_DIR = "~/code/experiments/native-java-agent-hacks/hotpatch"

RSYNC_EXCLUDES = [
    "build*/",
    "*.dylib",
    "*.so",
    "*.a",
    "*.o",
    "__pycache__/",
    ".git/",
    "Testing/",
    "*.jfr",
    "hs_err_pid*",
]


def run(cmd: list[str], check: bool = True) -> int:
    print(f"$ {' '.join(str(c) for c in cmd)}", flush=True)
    result = subprocess.run(cmd)
    if check and result.returncode != 0:
        print(f"ERROR: command exited with {result.returncode}", file=sys.stderr)
        sys.exit(result.returncode)
    return result.returncode


def sync(remote: str, dry_run: bool = False) -> int:
    """Rsync local hotpatch/ to remote."""
    print(f"\n=== Syncing to {remote}:{REMOTE_DIR} ===")
    cmd = ["rsync", "-az", "--delete", "--progress"]
    for exc in RSYNC_EXCLUDES:
        cmd += ["--exclude", exc]
    if dry_run:
        cmd.append("--dry-run")
    cmd += [str(SCRIPT_DIR) + "/", f"{remote}:{REMOTE_DIR}/"]
    return run(cmd, check=False)


def build(remote: str, build_dir: str, jdk: str | None) -> int:
    print(f"\n=== Building on {remote} ===")
    jdk_flag = f"--jdk {jdk}" if jdk else ""
    flags = " ".join(f for f in [f"--dir {build_dir}", jdk_flag] if f)
    return run(["ssh", remote, f"cd {REMOTE_DIR} && python3 build.py {flags}"], check=False)

def test(remote: str, build_dir: str, all_suites: bool, filter_pat: str | None) -> int:
    print(f"\n=== Running tests on {remote} ===")
    suite = "all" if all_suites else "standalone"
    filter_flag = f"--filter '{filter_pat}'" if filter_pat else ""
    flags = " ".join(f for f in [f"--suite {suite}", f"--dir {build_dir}", filter_flag] if f)
    return run(["ssh", remote, f"cd {REMOTE_DIR} && python3 test.py {flags}"], check=False)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("host", help="Remote host (hostname, user@host, or IP)")
    parser.add_argument("--build", action="store_true", help="Build after syncing")
    parser.add_argument("--test", action="store_true", help="Run tests after building")
    parser.add_argument("--all", action="store_true", help="Run all test suites (standalone + agent)")
    parser.add_argument("--dry-run", action="store_true", help="Show rsync changes without applying them")
    parser.add_argument("--dir", default="build-linux", help="Build directory on remote (default: build-linux)")
    parser.add_argument("--jdk", default=None, metavar="PATH", help="JDK path on remote host")
    parser.add_argument("--filter", default=None, metavar="PATTERN", help="Run only matching test cases")
    args = parser.parse_args()

    if args.test and not args.build:
        print("NOTE: --test implies --build (building before testing)", flush=True)
        args.build = True

    rc = sync(args.host, dry_run=args.dry_run)
    if rc != 0:
        sys.exit(rc)
    if args.dry_run:
        print("(dry run — no changes applied)")
        sys.exit(0)
    if args.build:
        rc = build(args.host, args.dir, args.jdk)
        if rc != 0:
            sys.exit(rc)
    if args.test:
        rc = test(args.host, args.dir, args.all, args.filter)
        sys.exit(rc)


if __name__ == "__main__":
    main()
