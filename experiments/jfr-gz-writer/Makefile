include ../../common.mk

# Collision-free scratch prefix for this agent's test/bench outputs
# (see HP_TMP_ROOT in common.mk): concurrent suite runs must not share
# fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,jfr-gz-writer)

TARGETS = libjfr_gz_writer.$(LIB_EXT)

RENAISSANCE_JAR ?= $(HOME)/renaissance/renaissance.jar
BENCH_SUITE     ?= scrabble
BENCH_REPS      ?= 10

all: $(TARGETS) Demo.class Bench.class

ZSTD_PREFIX ?= /opt/homebrew/opt/zstd

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz \
	  -I$(ZSTD_PREFIX)/include -L$(ZSTD_PREFIX)/lib -lzstd \
	  -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

Bench.class: Bench.java
	javac $(JAVAC_FLAGS) Bench.java

# ── Smoke test ────────────────────────────────────────────────────────────────

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f $(HP_TMP).test.jfr $(HP_TMP).test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=info,output=$(HP_TMP).test.jfr.gz \
	  -XX:StartFlightRecording=disk=true,duration=3s,filename=$(HP_TMP).test.jfr \
	  -cp . Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@cat $(HP_TMP).out
	@# Validate: no raw .jfr file, .gz must exist and contain valid JFR data.
	@python3 $(CURDIR)/validate.py $(HP_TMP).test.jfr.gz $(HP_TMP).test.jfr || exit 1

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
	    $(HP_TMP).bench-plain.jfr \
	  > $(HP_TMP).bench-plain.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log:"; tail -20 $(HP_TMP).bench-plain.log; exit 1; }
	@echo "--- gzip-9 ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=$(HP_TMP).bench-gz9.jfr.gz \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    $(HP_TMP).bench-gz9.jfr $(HP_TMP).bench-gz9.jfr.gz \
	  > $(HP_TMP).bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log:"; tail -20 $(HP_TMP).bench-gz9.log; exit 1; }
	@echo "--- zstd-max ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=$(HP_TMP).bench-zstdmax.jfr.zst \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    $(HP_TMP).bench-zstdmax.jfr $(HP_TMP).bench-zstdmax.jfr.zst \
	  > $(HP_TMP).bench-zstdmax.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-zstdmax.log \
	  || { echo "ERROR: no BENCH line in zstdmax log:"; tail -20 $(HP_TMP).bench-zstdmax.log; exit 1; }
	@echo ""
	@echo "--- size comparison ---"
	@python3 $(CURDIR)/bench_report.py --quick $(HP_TMP).bench
	@ls -lh \
	  $(HP_TMP).bench-plain.jfr \
	  $(HP_TMP).bench-gz9.jfr.gz \
	  $(HP_TMP).bench-zstdmax.jfr.zst \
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
	    $(HP_TMP).bench-plain.jfr \
	  > $(HP_TMP).bench-plain.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log (JVM crash?):"; tail -30 $(HP_TMP).bench-plain.log; exit 1; }
	@echo ""
	@echo "--- gzip-9 (full suite) ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=$(HP_TMP).bench-gz9.jfr.gz \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" all 0 \
	    $(HP_TMP).bench-gz9.jfr $(HP_TMP).bench-gz9.jfr.gz \
	  > $(HP_TMP).bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log (JVM crash?):"; tail -30 $(HP_TMP).bench-gz9.log; exit 1; }
	@echo ""
	@echo "--- zstd-max (full suite) ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=$(HP_TMP).bench-zstdmax.jfr.zst \
	  -cp . Bench agent "$(RENAISSANCE_JAR)" all 0 \
	    $(HP_TMP).bench-zstdmax.jfr $(HP_TMP).bench-zstdmax.jfr.zst \
	  > $(HP_TMP).bench-zstdmax.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-zstdmax.log \
	  || { echo "ERROR: no BENCH line in zstdmax log (JVM crash?):"; tail -30 $(HP_TMP).bench-zstdmax.log; exit 1; }
	@echo ""
	@echo "--- size comparison ---"
	@python3 $(CURDIR)/bench_report.py $(HP_TMP).bench
	@ls -lh \
	  $(HP_TMP).bench-plain.jfr \
	  $(HP_TMP).bench-gz9.jfr.gz \
	  $(HP_TMP).bench-zstdmax.jfr.zst \
	  2>/dev/null || true

clean:
	rm -f $(TARGETS) Demo.class Bench.class \
	  /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz \
	  /tmp/jfr-gz-bench-plain.* /tmp/jfr-gz-bench-gz9.* \
	  /tmp/jfr-gz-bench-zstdmax.* /tmp/hp-jfr-gz-writer.*
