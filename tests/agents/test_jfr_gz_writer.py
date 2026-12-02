"""experiments/jfr-gz-writer."""
import platform
import pytest

from conftest import REPO, agent, assert_no_crash, run

def test_jfr_gz_writer():
    out, code = run(["make", "-C", f"{REPO}/experiments/jfr-gz-writer", "test"],
                    timeout=120)
    assert code == 0, f"jfr-gz-writer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "JFR-GZ-WRITER gzExists=true" in out, \
        f"Expected gz output file to exist:\n{out}"
    assert "JFR-GZ-WRITER rawExists=false" in out, \
        f"Expected raw .jfr NOT to have bulk data:\n{out}"
    assert "JFR-GZ-WRITER gzValid=true" in out, \
        f"Expected .jfr.gz to be valid gzip:\n{out}"
    assert "JFR-GZ-WRITER jfrMagic=true" in out, \
        f"Expected JFR FLR magic inside the gz:\n{out}"


# ── option robustness: compress=/level= are operator-controlled ──────────────
# compress= is substring-matched (strstr) and level= goes through atoi, so junk
# values must be tolerated without crashing. Compression itself is proven by the
# make-test above; these only exercise the parse path.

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
    out, code = run(["java",
                     f"-agentpath:{agent('experiments/jfr-gz-writer')}={opts}",
                     "-version"], timeout=60)
    assert_no_crash(out, code, f"jfr-gz-writer option '{opts}'")
