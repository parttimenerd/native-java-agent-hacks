include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test/bench outputs
# (see HP_TMP_ROOT in common.mk): concurrent suite runs must not share
# fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,jfr-gz-writer)

TARGETS = $(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)

RENAISSANCE_JAR ?= $(HOME)/renaissance/renaissance.jar
BENCH_SUITE     ?= scrabble
BENCH_REPS      ?= 10

all: $(TARGETS) $(BUILD_DIR)/Demo.class $(BUILD_DIR)/Bench.class

# Libraries go after the source: with --as-needed (Ubuntu's default) libs
# listed before the objects that use them are dropped, leaving gzopen & co.
# undefined at load time.
# zstd: Homebrew on macOS (`brew install zstd`), libzstd-dev on Linux (system
# paths, so no prefix needed). Override with ZSTD_PREFIX=/path.
ifeq ($(UNAME_S),Darwin)
ZSTD_PREFIX ?= $(shell brew --prefix zstd 2>/dev/null || echo /opt/homebrew/opt/zstd)
endif
ZSTD_FLAGS = $(if $(ZSTD_PREFIX),-I$(ZSTD_PREFIX)/include -L$(ZSTD_PREFIX)/lib)

$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(ZSTD_FLAGS) -lzstd -lz
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

$(BUILD_DIR)/Bench.class: Bench.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Bench.java

# ── Smoke test ────────────────────────────────────────────────────────────────

test: $(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT) $(BUILD_DIR)/Demo.class
	@rm -f $(HP_TMP).test.jfr $(HP_TMP).test.jfr.gz
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)=info,output=$(HP_TMP).test.jfr.gz \
	  -XX:StartFlightRecording=disk=true,duration=3s,filename=$(HP_TMP).test.jfr \
	  -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@cat $(HP_TMP).out
	@# Validate: no raw .jfr file, .gz must exist and contain valid JFR data.
	@python3 $(CURDIR)/validate.py $(HP_TMP).test.jfr.gz $(HP_TMP).test.jfr || exit 1

check: test

.PHONY: all test check bench bench-quick clean

# ── Quick single-benchmark comparison ────────────────────────────────────────
# make bench-quick                            # scrabble x10 (fast sanity check)
# make bench-quick BENCH_SUITE=dotty BENCH_REPS=5

bench-quick: $(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT) $(BUILD_DIR)/Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== jfr-gz-writer quick bench: $(BENCH_SUITE) x$(BENCH_REPS) ==="
	@echo ""
	@echo "--- plain JFR ---"
	@java -cp $(BUILD_DIR) Bench plain "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    $(HP_TMP).bench-plain.jfr \
	  > $(HP_TMP).bench-plain.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log:"; tail -20 $(HP_TMP).bench-plain.log; exit 1; }
	@echo "--- gzip-9 ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=$(HP_TMP).bench-gz9.jfr.gz \
	  -cp $(BUILD_DIR) Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    $(HP_TMP).bench-gz9.jfr $(HP_TMP).bench-gz9.jfr.gz \
	  > $(HP_TMP).bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log:"; tail -20 $(HP_TMP).bench-gz9.log; exit 1; }
	@echo "--- zstd-max ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=$(HP_TMP).bench-zstdmax.jfr.zst \
	  -cp $(BUILD_DIR) Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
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

bench: $(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT) $(BUILD_DIR)/Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== jfr-gz-writer full-suite bench ==="
	@echo "(some benchmarks may fail on JDK 25 due to module access restrictions — this is expected)"
	@echo ""
	@echo "--- plain JFR (full suite, default reps) ---"
	@java -cp $(BUILD_DIR) Bench plain "$(RENAISSANCE_JAR)" all 0 \
	    $(HP_TMP).bench-plain.jfr \
	  > $(HP_TMP).bench-plain.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-plain.log \
	  || { echo "ERROR: no BENCH line in plain log (JVM crash?):"; tail -30 $(HP_TMP).bench-plain.log; exit 1; }
	@echo ""
	@echo "--- gzip-9 (full suite) ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)=compress=gz9,output=$(HP_TMP).bench-gz9.jfr.gz \
	  -cp $(BUILD_DIR) Bench agent "$(RENAISSANCE_JAR)" all 0 \
	    $(HP_TMP).bench-gz9.jfr $(HP_TMP).bench-gz9.jfr.gz \
	  > $(HP_TMP).bench-gz9.log 2>&1 || true
	@grep -q "^BENCH " $(HP_TMP).bench-gz9.log \
	  || { echo "ERROR: no BENCH line in gz9 log (JVM crash?):"; tail -30 $(HP_TMP).bench-gz9.log; exit 1; }
	@echo ""
	@echo "--- zstd-max (full suite) ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,output=$(HP_TMP).bench-zstdmax.jfr.zst \
	  -cp $(BUILD_DIR) Bench agent "$(RENAISSANCE_JAR)" all 0 \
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
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-jfr-gz-writer.*
