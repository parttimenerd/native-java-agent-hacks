#!/usr/bin/env python3
"""
build.py — Configure and build the hotpatch test suite.

Usage:
  ./build.py                  # release build in build-jdk21/ (uses JAVA_HOME)
  ./build.py --clean          # wipe build dir first
  ./build.py --dir build-lin  # override build directory
  ./build.py --jobs 8         # parallel build jobs (default: nproc)
  ./build.py --verbose        # show full compiler output
  ./build.py --jdk /path/to/jdk  # override JDK path
  ./build.py --ssh user@host  # build on a remote host (rsync then build)

Examples:
  ./build.py --clean
  ./build.py --ssh user@linux-host --dir build-linux
"""

import argparse
import os
import shutil
import subprocess
import sys
import platform
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent


def find_jdk() -> Path | None:
    """Locate a JDK: JAVA_HOME env, then common install prefixes."""
    if java_home := os.environ.get("JAVA_HOME"):
        return Path(java_home)
    candidates: list[Path] = []
    system = platform.system()
    home = Path.home()
    if system == "Darwin":
        # macOS: /Library/Java/JavaVirtualMachines/*/Contents/Home
        jvms = Path("/Library/Java/JavaVirtualMachines")
        if jvms.exists():
            candidates = sorted(
                [d / "Contents" / "Home" for d in jvms.iterdir() if d.is_dir()],
                reverse=True,
            )
    elif system == "Linux":
        for prefix in [Path("/usr/lib/jvm"), Path("/usr/java")]:
            if prefix.exists():
                candidates = sorted(
                    [d for d in prefix.iterdir()
                     if d.is_dir() and not d.name.startswith("default")],
                    reverse=True,
                )
    # Also check ~/.m2/jdks (used by Maven Toolchains / Eclipse Adoptium installer)
    m2_jdks = home / ".m2" / "jdks"
    if m2_jdks.exists():
        candidates += sorted(
            [d for d in m2_jdks.iterdir() if d.is_dir()],
            reverse=True,
        )
    for c in candidates:
        if (c / "include").exists():
            return c
    return None


def run(cmd: list[str], cwd: Path | None = None, check: bool = True) -> int:
    print(f"$ {' '.join(str(c) for c in cmd)}", flush=True)
    result = subprocess.run(cmd, cwd=cwd)
    if check and result.returncode != 0:
        print(f"ERROR: command exited with {result.returncode}", file=sys.stderr)
        sys.exit(result.returncode)
    return result.returncode


def build_local(args: argparse.Namespace) -> int:
    build_dir = SCRIPT_DIR / args.dir

    if args.clean and build_dir.exists():
        print(f"Removing {build_dir}")
        shutil.rmtree(build_dir)

    jdk = Path(args.jdk) if args.jdk else find_jdk()
    if jdk is None:
        print("ERROR: JDK not found. Set JAVA_HOME or pass --jdk.", file=sys.stderr)
        return 1
    print(f"Using JDK: {jdk}")

    jobs = args.jobs or os.cpu_count() or 4

    cmake_args = [
        "cmake",
        "-B", str(build_dir),
        "-S", str(SCRIPT_DIR),
        f"-DCMAKE_BUILD_TYPE=RelWithDebInfo",
        f"-DJAVA_HOME={jdk}",
    ]
    if not build_dir.exists():
        run(cmake_args)
    else:
        # Reconfigure (fast, cmake is idempotent)
        run(cmake_args)

    build_args = [
        "cmake", "--build", str(build_dir),
        "--parallel", str(jobs),
    ]
    if args.verbose:
        build_args.append("--verbose")

    return run(build_args, check=False)


def build_remote(args: argparse.Namespace) -> int:
    """Rsync sources to the remote and build there."""
    remote = args.ssh
    remote_dir = f"~/code/experiments/native-java-agent-hacks/hotpatch"

    # Sync sources (exclude build dirs and generated artifacts)
    rsync_cmd = [
        "rsync", "-az", "--delete",
        "--exclude=build*/",
        "--exclude=*.dylib",
        "--exclude=*.so",
        "--exclude=*.a",
        "--exclude=__pycache__/",
        "--exclude=.git/",
        str(SCRIPT_DIR) + "/",
        f"{remote}:{remote_dir}/",
    ]
    rc = run(rsync_cmd, check=False)
    if rc != 0:
        return rc

    # Build remotely
    remote_build = args.dir
    clean_flag = "--clean" if args.clean else ""
    jobs_flag = f"--jobs {args.jobs}" if args.jobs else ""
    verbose_flag = "--verbose" if args.verbose else ""
    jdk_flag = f"--jdk {args.jdk}" if args.jdk else ""

    flags = " ".join(f for f in [clean_flag, jobs_flag, verbose_flag, jdk_flag] if f)
    ssh_cmd = [
        "ssh", remote,
        f"cd {remote_dir} && python3 build.py --dir {remote_build} {flags}",
    ]
    return run(ssh_cmd, check=False)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dir", default="build-jdk21", help="Build directory name (default: build-jdk21)")
    parser.add_argument("--clean", action="store_true", help="Remove build dir before configuring")
    parser.add_argument("--jobs", type=int, default=None, help="Parallel build jobs")
    parser.add_argument("--verbose", action="store_true", help="Show full compiler output")
    parser.add_argument("--jdk", default=None, help="Path to JDK (overrides JAVA_HOME)")
    parser.add_argument("--ssh", default=None, metavar="HOST", help="Build on remote host via SSH")
    args = parser.parse_args()

    if args.ssh:
        sys.exit(build_remote(args))
    else:
        sys.exit(build_local(args))


if __name__ == "__main__":
    main()
