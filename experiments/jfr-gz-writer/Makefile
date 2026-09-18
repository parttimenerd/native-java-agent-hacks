include ../../common.mk

TARGETS = libjfr_gz_writer.$(LIB_EXT)

RENAISSANCE_JAR  ?= $(HOME)/renaissance/renaissance.jar
BENCH_SUITE      ?= scrabble
BENCH_REPS       ?= 10
DICT_OUT         ?= /tmp/jfr-gz-dict.zstd
DICT_SIZE        ?= 524288
TRAINING_DATA_DIR ?= /tmp/jfr-gz-training-data
DICT_PACKAGE_DIR  ?= dicts

all: $(TARGETS) Demo.class Bench.class CollectJfr.class

ZSTD_PREFIX ?= /opt/homebrew/opt/zstd

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz \
	  -I$(ZSTD_PREFIX)/include -L$(ZSTD_PREFIX)/lib -lzstd \
	  -o $@ $<
	@echo "Built: $@"

CollectJfr.class: CollectJfr.java
	javac CollectJfr.java

	javac Demo.java

Bench.class: Bench.java
	javac Bench.java

# ── Smoke test ────────────────────────────────────────────────────────────────

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=info,output=/tmp/jfr-gz-writer-test.jfr.gz \
	  -cp . Demo > /tmp/jfr_gz_writer_out.txt 2>&1 \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/jfr_gz_writer_out.txt \
	  && cat /tmp/jfr_gz_writer_out.txt \
	  && echo "PASS: jfr-gz-writer" \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer"; exit 1; }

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
	@if [ -f "$(DICT_OUT)" ]; then \
	  echo "--- zstd-dict ---"; \
	  java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,dict=$(DICT_OUT),output=/tmp/jfr-gz-bench-dict.jfr.zst \
	    -cp . Bench agent "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	      /tmp/jfr-gz-bench-dict.jfr /tmp/jfr-gz-bench-dict.jfr.zst \
	    > /tmp/jfr-gz-bench-dict.log 2>&1 || true; \
	  grep -q "^BENCH " /tmp/jfr-gz-bench-dict.log \
	    || { echo "ERROR: no BENCH line in dict log:"; tail -20 /tmp/jfr-gz-bench-dict.log; exit 1; }; \
	fi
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
# make bench DICT_OUT=/tmp/jfr-gz-dict.zstd   # include dict variant if available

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
	@if [ -f "$(DICT_OUT)" ]; then \
	  echo "--- zstd-dict (full suite) ---"; \
	  java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=compress=zstdmax,dict=$(DICT_OUT),output=/tmp/jfr-gz-bench-dict.jfr.zst \
	    -cp . Bench agent "$(RENAISSANCE_JAR)" all 0 \
	      /tmp/jfr-gz-bench-dict.jfr /tmp/jfr-gz-bench-dict.jfr.zst \
	    > /tmp/jfr-gz-bench-dict.log 2>&1 || true; \
	  grep -q "^BENCH " /tmp/jfr-gz-bench-dict.log \
	    || { echo "ERROR: no BENCH line in dict log (JVM crash?):"; tail -30 /tmp/jfr-gz-bench-dict.log; exit 1; }; \
	  echo ""; \
	fi
	@echo "--- size comparison ---"
	@python3 $(CURDIR)/bench_report.py
	@ls -lh \
	  /tmp/jfr-gz-bench-plain.jfr \
	  /tmp/jfr-gz-bench-gz9.jfr.gz \
	  /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  2>/dev/null || true

# ── Train a zstd dictionary from a plain JFR recording ───────────────────────
# Collects a fresh JFR via a benchmark run, combines it with the full-suite JFR
# (/tmp/jfr-gz-bench-plain.jfr if present) and any extra JFR files in
# EXTRA_JFR_DIRS, splits everything into 4 KB blocks, and trains a 512 KB dict.
#
# Best results come from diverse, large recordings.  The full-suite bench JFR
# (~1.2 MB, 16 benchmark workloads) alone improves the dict dramatically; extra
# directories with similar workloads add diminishing returns.
#
# Recommended workflow:
#   make bench        # produces /tmp/jfr-gz-bench-plain.jfr
#   make train-dict   # incorporates it automatically
#   make bench DICT_OUT=$(DICT_OUT)   # re-bench with better dict
#
# make train-dict                                       # scrabble + full-suite if present
# make train-dict BENCH_SUITE=dotty                     # different quick-bench workload
# make train-dict EXTRA_JFR_DIRS="dir1 dir2"           # add more recordings

EXTRA_JFR_DIRS ?=

train-dict: libjfr_gz_writer.$(LIB_EXT) Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== training zstd dictionary from JFR samples ==="
	@echo ""
	@echo "--- collecting training JFR ($(BENCH_SUITE) x$(BENCH_REPS)) ---"
	@java -cp . Bench plain "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-train.jfr \
	  > /tmp/jfr-gz-train.log 2>&1 || true
	@grep -q "^BENCH " /tmp/jfr-gz-train.log \
	  || { echo "ERROR: no BENCH line in train log:"; tail -20 /tmp/jfr-gz-train.log; exit 1; }
	@echo "--- splitting JFR files into 4 KB blocks for training ---"
	@rm -rf /tmp/jfr-gz-train-samples && mkdir /tmp/jfr-gz-train-samples
	@python3 tools/split_jfr_samples.py /tmp/jfr-gz-train-samples $(EXTRA_JFR_DIRS)
	@echo "--- training dictionary (target: $(DICT_OUT), size: $(DICT_SIZE) B) ---"
	@zstd --train /tmp/jfr-gz-train-samples/*.bin -o "$(DICT_OUT)" --maxdict=$(DICT_SIZE) 2>&1
	@ls -lh "$(DICT_OUT)"
	@rm -rf /tmp/jfr-gz-train-samples
	@echo ""
	@echo "Dictionary ready at $(DICT_OUT)"
	@echo "Use with: make bench-quick DICT_OUT=$(DICT_OUT)"
	@echo "       or: make bench      DICT_OUT=$(DICT_OUT)"

# ── Collect training data across JDK versions and JFR configs ────────────────
# Runs Renaissance 'all' under JDK 21 + JDK 25 × 4 JFR configs (default,
# profile, gc, gc_details).  JDKs are auto-detected from sdkman; override with
# JDK_HOMES="<path1> <path2>".  Runs both JDKs in parallel; each JDK's 4 configs
# run sequentially so they don't fight for CPU.
#
# Produces:  $(TRAINING_DATA_DIR)/jdk{21,25}_{default,profile,gc,gc_details}.jfr
# Total:     ~400-800 MB (varies by JFR config verbosity)
#
# make collect-training-data
# make collect-training-data JDK_HOMES="/path/to/jdk21 /path/to/jdk25"

JDK_HOMES ?=

collect-training-data: CollectJfr.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; exit 1; }
	@bash $(CURDIR)/tools/collect_training_data.sh \
	  "$(RENAISSANCE_JAR)" "$(TRAINING_DATA_DIR)" $(JDK_HOMES)

# ── Train one dictionary per JDK × config from collected training data ────────
# Reads jdk{N}_{config}.jfr files from TRAINING_DATA_DIR and produces one
# $(DICT_SIZE)-byte zstd dictionary per (jdk, config) combination.
# Output: $(DICT_PACKAGE_DIR)/jfr-dict-{jdkN}-{config}.zstd
#         $(DICT_PACKAGE_DIR)/jfr-dict-latest-{config}.zstd  (symlink to newest)
#
# Why per-JDK: JFR metadata encodes JVM-version-specific event schemas; mixing
# JDK versions in training hurts compression of each.
# Why per-config: profile.jfc adds method sampling events; gc.jfc/gc_details.jfc
# add detailed GC events — each config's byte distribution differs significantly.
#
# make train-dicts-per-config
# make train-dicts-per-config TRAINING_DATA_DIR=/tmp/jfr-gz-training-data

train-dicts-per-config:
	@test -d "$(TRAINING_DATA_DIR)" \
	  || { echo "Training data not found: $(TRAINING_DATA_DIR)"; echo "Run: make collect-training-data"; exit 1; }
	@mkdir -p "$(DICT_PACKAGE_DIR)"
	@python3 $(CURDIR)/tools/train_dicts_per_config.py \
	  "$(TRAINING_DATA_DIR)" "$(DICT_PACKAGE_DIR)" "$(DICT_SIZE)"

# ── Train dictionary from collected training data (single combined dict) ──────
# Splits all .jfr files in TRAINING_DATA_DIR into 4 KB blocks and trains a
# single $(DICT_SIZE)-byte zstd dictionary.  Use train-dicts-per-config for
# better per-workload compression ratios.
#
# make train-dict-full
# make train-dict-full DICT_SIZE=524288 DICT_OUT=/tmp/jfr-gz-dict.zstd

train-dict-full:
	@test -d "$(TRAINING_DATA_DIR)" \
	  || { echo "Training data not found: $(TRAINING_DATA_DIR)"; echo "Run: make collect-training-data"; exit 1; }
	@echo "=== training zstd dictionary from $(TRAINING_DATA_DIR) ==="
	@echo ""
	@echo "--- splitting JFR files into 4 KB blocks ---"
	@rm -rf /tmp/jfr-gz-train-samples && mkdir /tmp/jfr-gz-train-samples
	@python3 $(CURDIR)/tools/split_jfr_samples.py \
	  /tmp/jfr-gz-train-samples $(TRAINING_DATA_DIR) $(EXTRA_JFR_DIRS)
	@echo "--- training dictionary ($(DICT_OUT), $(DICT_SIZE) B) ---"
	@zstd --train /tmp/jfr-gz-train-samples/*.bin \
	  --maxdict=$(DICT_SIZE) -o "$(DICT_OUT)" 2>&1
	@ls -lh "$(DICT_OUT)"
	@rm -rf /tmp/jfr-gz-train-samples

# ── Package dictionary for distribution ──────────────────────────────────────
# Copies the trained dictionary into $(DICT_PACKAGE_DIR)/ with a version tag
# derived from the current date and JDK versions present in TRAINING_DATA_DIR.
# The packaged dict can be committed to the repo and shipped alongside the agent.
#
# make package-dict
# make package-dict DICT_OUT=/tmp/jfr-gz-dict.zstd DICT_PACKAGE_DIR=dicts

package-dict:
	@test -f "$(DICT_OUT)" \
	  || { echo "Dict not found: $(DICT_OUT)"; echo "Run: make train-dict-full"; exit 1; }
	@mkdir -p "$(DICT_PACKAGE_DIR)"
	@python3 -c "\
import os, glob, shutil, datetime; \
jfrs = glob.glob('$(TRAINING_DATA_DIR)/*.jfr'); \
jdks = sorted(set(os.path.basename(f).split('_')[0] for f in jfrs)); \
tag  = datetime.date.today().strftime('%Y%m%d') + '-' + '-'.join(jdks); \
dst  = '$(DICT_PACKAGE_DIR)/jfr-dict-' + tag + '.zstd'; \
shutil.copy('$(DICT_OUT)', dst); \
sz   = os.path.getsize(dst); \
print(f'Packaged: {dst} ({sz//1024} KB)'); \
latest = '$(DICT_PACKAGE_DIR)/jfr-dict-latest.zstd'; \
os.path.exists(latest) and os.remove(latest); \
shutil.copy(dst, latest); \
print(f'Symlinked: {latest}'); \
"

clean:
	rm -f $(TARGETS) Demo.class Bench.class CollectJfr.class /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz \
	  /tmp/jfr-gz-bench-plain.jfr \
	  /tmp/jfr-gz-bench-gz9.jfr.gz \
	  /tmp/jfr-gz-bench-zstdmax.jfr.zst \
	  /tmp/jfr-gz-bench-dict.jfr.zst \
	  /tmp/jfr-gz-bench-plain.log \
	  /tmp/jfr-gz-bench-gz9.log \
	  /tmp/jfr-gz-bench-zstdmax.log \
	  /tmp/jfr-gz-bench-dict.log \
	  /tmp/jfr-gz-train.jfr /tmp/jfr-gz-train.log
