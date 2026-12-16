#!/usr/bin/env python3
"""
test.py — Run the hotpatch test suite (standalone and agent tests).

Usage:
  ./test.py                        # standalone tests in build-jdk21/
  ./test.py --suite standalone     # only standalone (no JVM needed)
  ./test.py --suite agent          # only JVM agent test
  ./test.py --dir build-linux      # different build directory
  ./test.py --filter "inline*"     # run only matching test cases
  ./test.py --ssh user@host        # run on remote host
  ./test.py --ssh user@host --build  # also rebuild before running

Examples:
  ./test.py --suite standalone --filter "patch_inline*"
  ./test.py --ssh user@linux-host --suite standalone
"""

import argparse
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent

SUITES = ["standalone", "agent", "all"]


def run(cmd: list[str], cwd: Path | None = None, check: bool = False) -> int:
    print(f"$ {' '.join(str(c) for c in cmd)}", flush=True)
    result = subprocess.run(cmd, cwd=cwd)
    return result.returncode


def run_standalone(build_dir: Path, binary: str, filter_pat: str | None) -> int:
    exe = build_dir / binary
    if not exe.exists():
        print(f"ERROR: {exe} not found — run build.py first", file=sys.stderr)
        return 1
    cmd = [str(exe)]
    if filter_pat:
        cmd += [f"--test-case={filter_pat}"]
    cmd += ["--duration=true", "--order-by=name"]
    return run(cmd, cwd=build_dir)


def run_ctest(build_dir: Path, label: str, filter_pat: str | None) -> int:
    if not (build_dir / "CTestTestfile.cmake").exists():
        print(f"ERROR: {build_dir}/CTestTestfile.cmake not found — run build.py first", file=sys.stderr)
        return 1
    cmd = [
        "ctest",
        "--test-dir", str(build_dir),
        "--output-on-failure",
        "--timeout", "120",
        "-L", label,
    ]
    if filter_pat:
        cmd += ["-R", filter_pat]
    return run(cmd)


def tests_local(args: argparse.Namespace) -> int:
    build_dir = SCRIPT_DIR / args.dir
    suite = args.suite
    filter_pat = args.filter

    rc = 0
    if suite in ("standalone", "all"):
        print("\n=== standalone tests ===")
        rc |= run_standalone(build_dir, "hotpatch_standalone_tests", filter_pat)

    if suite in ("agent", "all"):
        print("\n=== agent tests (JVM) ===")
        rc |= run_ctest(build_dir, "agent", filter_pat)

    if rc == 0:
        print("\nAll requested tests PASSED.")
    else:
        print(f"\nTests FAILED (exit code {rc}).", file=sys.stderr)
    return rc


def tests_remote(args: argparse.Namespace) -> int:
    remote = args.ssh
    remote_dir = "~/code/experiments/native-java-agent-hacks/hotpatch"

    if args.build:
        # Sync + build first
        import os
        rsync_cmd = [
            "rsync", "-az", "--delete",
            "--exclude=build*/",
            "--exclude=*.dylib", "--exclude=*.so", "--exclude=*.a",
            "--exclude=__pycache__/", "--exclude=.git/",
            str(SCRIPT_DIR) + "/",
            f"{remote}:{remote_dir}/",
        ]
        rc = run(rsync_cmd)
        if rc != 0:
            return rc
        build_flags = f"--dir {args.dir}"
        rc = run(["ssh", remote, f"cd {remote_dir} && python3 build.py {build_flags}"])
        if rc != 0:
            return rc

    suite_flag = f"--suite {args.suite}"
    dir_flag = f"--dir {args.dir}"
    filter_flag = f"--filter '{args.filter}'" if args.filter else ""
    flags = " ".join(f for f in [suite_flag, dir_flag, filter_flag] if f)

    return run(["ssh", remote, f"cd {remote_dir} && python3 test.py {flags}"])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--suite", choices=SUITES, default="standalone",
                        help="Which test suite to run (default: standalone)")
    parser.add_argument("--dir", default="build-jdk21", help="Build directory name (default: build-jdk21)")
    parser.add_argument("--filter", default=None, metavar="PATTERN",
                        help="Run only test cases matching this glob pattern")
    parser.add_argument("--ssh", default=None, metavar="HOST",
                        help="Run tests on remote host via SSH")
    parser.add_argument("--build", action="store_true",
                        help="Sync sources and rebuild before running (only with --ssh)")
    args = parser.parse_args()

    if args.ssh:
        sys.exit(tests_remote(args))
    else:
        sys.exit(tests_local(args))


if __name__ == "__main__":
    main()
