include ../../common.mk

TARGETS = libjfr_gz_writer.$(LIB_EXT)

RENAISSANCE_JAR ?= $(HOME)/renaissance/renaissance.jar
BENCH_SUITE     ?= scrabble
BENCH_REPS      ?= 3

all: $(TARGETS) Demo.class Bench.class

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

Bench.class: Bench.java
	javac Bench.java

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=info,output=/tmp/jfr-gz-writer-test.jfr.gz \
	  -cp . Demo > /tmp/jfr_gz_writer_out.txt 2>&1 \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/jfr_gz_writer_out.txt \
	  && cat /tmp/jfr_gz_writer_out.txt \
	  && echo "PASS: jfr-gz-writer" \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer"; exit 1; }

# ── Renaissance size benchmark ────────────────────────────────────────────────
# Runs BENCH_SUITE with and without the agent, then prints a size comparison.
# Override defaults: make bench BENCH_SUITE=dec-tree BENCH_REPS=5
bench: libjfr_gz_writer.$(LIB_EXT) Bench.class
	@test -f "$(RENAISSANCE_JAR)" \
	  || { echo "Renaissance jar not found: $(RENAISSANCE_JAR)"; echo "Set RENAISSANCE_JAR=<path>"; exit 1; }
	@echo "=== jfr-gz-writer bench: $(BENCH_SUITE) x$(BENCH_REPS) ==="
	@echo ""
	@echo "--- plain JFR (no agent) ---"
	@java -cp . \
	  Bench plain "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-bench-plain.jfr \
	  2>/tmp/jfr-gz-bench-plain.log \
	  || { cat /tmp/jfr-gz-bench-plain.log; exit 1; }
	@echo ""
	@echo "--- with jfr-gz-writer agent ---"
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT)=output=/tmp/jfr-gz-bench-agent.jfr.gz \
	  -cp . \
	  Bench gz "$(RENAISSANCE_JAR)" "$(BENCH_SUITE)" "$(BENCH_REPS)" \
	    /tmp/jfr-gz-bench-agent.jfr /tmp/jfr-gz-bench-agent.jfr.gz \
	  2>/tmp/jfr-gz-bench-agent.log \
	  || { cat /tmp/jfr-gz-bench-agent.log; exit 1; }
	@echo ""
	@echo "--- size comparison ---"
	@python3 -c "
import re

def parse_bench(path):
    with open(path) as fh:
        for line in fh:
            m = re.search(r'jfr_bytes=(\d+).*gz_bytes=(\d+)', line)
            if m:
                return int(m.group(1)), int(m.group(2))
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
    print('  plain log tail:', open('/tmp/jfr-gz-bench-plain.log').read()[-300:])
    print('  agent log tail:', open('/tmp/jfr-gz-bench-agent.log').read()[-300:])
"
	@ls -lh /tmp/jfr-gz-bench-plain.jfr /tmp/jfr-gz-bench-agent.jfr.gz 2>/dev/null || true

check: test

clean:
	rm -f $(TARGETS) Demo.class Bench.class /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz \
	  /tmp/jfr-gz-bench-plain.jfr /tmp/jfr-gz-bench-agent.jfr \
	  /tmp/jfr-gz-bench-agent.jfr.gz \
	  /tmp/jfr-gz-bench-plain.log /tmp/jfr-gz-bench-agent.log
