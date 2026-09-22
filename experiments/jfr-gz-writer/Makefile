include ../../common.mk

TARGETS = libjfr_gz_writer.$(LIB_EXT)

RENAISSANCE_JAR ?= $(HOME)/renaissance/renaissance.jar
BENCH_SUITE     ?= scrabble
BENCH_REPS      ?= 10

all: $(TARGETS) Demo.class Bench.class

ZSTD_PREFIX ?= /opt/homebrew/opt/zstd

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz \
	  -I$(ZSTD_PREFIX)/include -L$(ZSTD_PREFIX)/lib -lzstd \
	  -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

Bench.class: Bench.java
	javac Bench.java

# ── Smoke test ────────────────────────────────────────────────────────────────

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=info,output=/tmp/jfr-gz-writer-test.jfr.gz \
	  -XX:StartFlightRecording=disk=true,duration=3s,filename=/tmp/jfr-gz-writer-test.jfr \
	  -cp . Demo > /tmp/jfr_gz_writer_out.txt 2>&1 \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@cat /tmp/jfr_gz_writer_out.txt
	@# Validate: no raw .jfr file, .gz must exist and contain valid JFR data.
	@python3 -c "import sys,os,gzip; gz='/tmp/jfr-gz-writer-test.jfr.gz'; raw='/tmp/jfr-gz-writer-test.jfr'; (os.path.exists(raw) and os.path.getsize(raw) > 512) and (print('FAIL: raw .jfr present') or sys.exit(1)); (not os.path.exists(gz) or os.path.getsize(gz)==0) and (print('FAIL: .gz missing/empty') or sys.exit(1)); h=gzip.open(gz,'rb').read(4); h[:3]!=b'FLR' and (print(f'FAIL: bad JFR magic: {h!r}') or sys.exit(1)); print('PASS: jfr-gz-writer')" || exit 1

check: test

# ── Quick single-benchmark comparison ────────────────────────────────────────
# make bench-quick                            # scrabble x10 (fast sanity check)
# make bench-quick BENCH_SUITE=dotty BENCH_REPS=5

bench-quick: libjfr_gz_writer.$(LIB_EXT) Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== jfr-gz-writer quick bench: $(BENCH_SUITE) x$(BENCH_REPS) ==="
	@echo ""
	@echo "--- plain JFR ---"
	@java -cp . Bench plain "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-bench-plain.jfr \
	  > /tmp/jfr-gz-bench-plain.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log:"; tail -20 /tmp/jfr-gz-bench-plain.log; exit 1; }
	@echo "--- gzip-9 ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=/tmp/jfr-gz-bench-gz9.jfr.gz \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-bench-gz9.jfr /tmp/jfr-gz-bench-gz9.jfr.gz \
	  > /tmp/jfr-gz-bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log:"; tail -20 /tmp/jfr-gz-bench-gz9.log; exit 1; }
	@echo "--- zstd-max ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=/tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-bench-zstdmax.jfr /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  > /tmp/jfr-gz-bench-zstdmax.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-zstdmax.log \
	  || { echo "ERROR: no BENCH line in zstdmax log:"; tail -20 /tmp/jfr-gz-bench-zstdmax.log; exit 1; }
	@echo ""
	@echo "--- size comparison ---"
	@python3 $(CURDIR)/bench_report.py --quick
	@ls -lh \
	  /tmp/jfr-gz-bench-plain.jfr \
	  /tmp/jfr-gz-bench-gz9.jfr.gz \
	  /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  2>/dev/null || true

# ── Full Renaissance suite benchmark ─────────────────────────────────────────
# Runs ALL benchmarks at default repetitions.  Takes 20-40 min.
# make bench

bench: libjfr_gz_writer.$(LIB_EXT) Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== jfr-gz-writer full-suite bench ==="
	@echo "(some benchmarks may fail on JDK 25 due to module access restrictions — this is expected)"
	@echo ""
	@echo "--- plain JFR (full suite, default reps) ---"
	@java -cp . Bench plain "$(RENAISSANCE_JAR)" all 0 \
	    /tmp/jfr-gz-bench-plain.jfr \
	  > /tmp/jfr-gz-bench-plain.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log (JVM crash?):"; tail -30 /tmp/jfr-gz-bench-plain.log; exit 1; }
	@echo ""
	@echo "--- gzip-9 (full suite) ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=/tmp/jfr-gz-bench-gz9.jfr.gz \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" all 0 \
	    /tmp/jfr-gz-bench-gz9.jfr /tmp/jfr-gz-bench-gz9.jfr.gz \
	  > /tmp/jfr-gz-bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log (JVM crash?):"; tail -30 /tmp/jfr-gz-bench-gz9.log; exit 1; }
	@echo ""
	@echo "--- zstd-max (full suite) ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=/tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" all 0 \
	    /tmp/jfr-gz-bench-zstdmax.jfr /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  > /tmp/jfr-gz-bench-zstdmax.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-bench-zstdmax.log \
	  || { echo "ERROR: no BENCH line in zstdmax log (JVM crash?):"; tail -30 /tmp/jfr-gz-bench-zstdmax.log; exit 1; }
	@echo ""
	@echo "--- size comparison ---"
	@python3 $(CURDIR)/bench_report.py
	@ls -lh \
	  /tmp/jfr-gz-bench-plain.jfr \
	  /tmp/jfr-gz-bench-gz9.jfr.gz \
	  /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  2>/dev/null || true

clean:
	rm -f $(TARGETS) Demo.class Bench.class /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz \
	  /tmp/jfr-gz-bench-plain.jfr \
	  /tmp/jfr-gz-bench-gz9.jfr.gz \
	  /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  /tmp/jfr-gz-bench-plain.log \
	  /tmp/jfr-gz-bench-gz9.log \
	  /tmp/jfr-gz-bench-zstdmax.log
