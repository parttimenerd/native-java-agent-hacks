"""experiments/jfr-gz-writer.

Besides `make test` (validate.py: gzip exists, contains the FLR magic, no raw
.jfr left), the tests below run the Demo with each codec into pytest's
tmp_path and check that the output decompresses to a recording the JDK's own
`jfr` tool can read.
"""
import gzip
import os
import shutil

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run

JGW = "experiments/jfr-gz-writer"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"


@pytest.fixture(scope="module", autouse=True)
def _built():
    out, code = run(["make", "-C", f"{REPO}/{JGW}", "all"], timeout=300)
    assert code == 0, f"build failed:\n{out}"


def test_jfr_gz_writer():
    out, code = run(["make", "-C", f"{REPO}/{JGW}", "test"], timeout=120)
    assert code == 0, f"jfr-gz-writer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    for line in ["gzExists=true", "rawExists=false", "gzValid=true", "jfrMagic=true"]:
        assert f"JFR-GZ-WRITER {line}" in out, f"Expected {line}:\n{out}"


def _record(tmp_path, opts, out_name):
    raw = tmp_path / "rec.jfr"
    out_file = tmp_path / out_name
    out, code = run(["java", f"-agentpath:{agent(JGW)}=info,output={out_file},{opts}",
                     f"-XX:StartFlightRecording=disk=true,duration=3s,filename={raw}",
                     "-cp", agent_cp(JGW), "Demo"], timeout=120)
    assert code == 0 and "DEMO-PASS" in out, out
    assert out_file.exists() and out_file.stat().st_size > 0, f"no output file:\n{out}"
    assert not raw.exists(), f"raw recording left on disk:\n{out}"
    return out_file, out


def _assert_readable_jfr(path, out):
    """The JDK's `jfr summary` parses the whole recording."""
    jfr = shutil.which("jfr") or os.path.join(os.path.dirname(shutil.which("java")), "jfr")
    res, code = run([jfr, "summary", str(path)], timeout=60)
    assert code == 0 and "jdk." in res, f"jfr summary failed:\n{res}\nagent log:\n{out}"


@pytest.mark.parametrize("opts", ["compress=gz", "compress=gz9"])
def test_gzip_output_is_a_readable_recording(tmp_path, opts):
    out_file, out = _record(tmp_path, opts, "rec.jfr.gz")
    data = gzip.decompress(out_file.read_bytes())
    assert data[:4] == b"FLR\0", data[:16]
    plain = tmp_path / "decompressed.jfr"
    plain.write_bytes(data)
    _assert_readable_jfr(plain, out)
    # The summary is logged once even though VMDeath and Agent_OnUnload both
    # run the shutdown path.
    assert out.count("session total") == 1, out
    assert "JfrChunkWriter fd field discovered at +" in out, out


def test_zstd_output(tmp_path):
    out_file, out = _record(tmp_path, "compress=zstdmax", "rec.jfr.zst")
    assert out_file.read_bytes()[:4] == ZSTD_MAGIC, "not a zstd frame"
    zstd = shutil.which("zstd")
    if zstd is None:
        return  # magic checked; no CLI to decompress with
    plain = tmp_path / "decompressed.jfr"
    res, code = run([zstd, "-q", "-d", str(out_file), "-o", str(plain)])
    assert code == 0, res
    _assert_readable_jfr(plain, out)


# ── option robustness: compress=/level= are operator-controlled ──────────────

GZ_BOGUS_OPTS = [
    "compress=bogus",            # unknown codec — falls through to default
    "level=abc",                 # non-numeric level -> atoi 0
    "level=-3",                  # negative zstd level
    "level=999",                 # level above zstd's maximum
    "compress=zstd,level=abc",   # valid codec + junk level
]


@pytest.mark.parametrize("opts", GZ_BOGUS_OPTS,
                         ids=["codec-bogus", "lvl-alpha", "lvl-neg", "lvl-huge",
                              "codec-ok-lvl-junk"])
def test_jfr_gz_writer_survives_bogus_options(opts):
    out, code = run(["java", f"-agentpath:{agent(JGW)}={opts}", "-version"], timeout=60)
    assert_no_crash(out, code, f"jfr-gz-writer option '{opts}'")
