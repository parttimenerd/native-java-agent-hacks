# tty-capture — three agents that capture HotSpot's internal tty stream.
#
#   make            build build/libtty_{compressor,ws,jfr}.{so,dylib} + test classes
#   make check      fast end-to-end checks of all three agents (PASS: tty-capture)
#   make check-all  check + extra option/edge-case checks
#   make demo       run each agent once, verbosely, and show what it captured
#
# Every check runs the JVM in its own scratch directory under /tmp, so capture
# files never land in the source tree and parallel `make` runs do not collide.
# The thorough behavioural suite is tests/agents/test_tty_capture.py (pytest).

include ../common.mk

BUILD_DIR = build

# C++20 for std::span / string_view::starts_with in agents/common.
override CXXFLAGS := $(subst -std=c++17,-std=c++20,$(CXXFLAGS)) -I$(CURDIR)
LDFLAGS += -lz

COMMON_H  = agents/common/agent_common.h

TARGET_COMPRESSOR = $(BUILD_DIR)/libtty_compressor.$(LIB_EXT)
TARGET_WS         = $(BUILD_DIR)/libtty_ws.$(LIB_EXT)
TARGET_JFR        = $(BUILD_DIR)/libtty_jfr.$(LIB_EXT)
AGENTS            = $(TARGET_COMPRESSOR) $(TARGET_WS) $(TARGET_JFR)

# TtyLogEvent.class is embedded into libtty_jfr as a C byte array.
JFR_EVENT_CLASS = $(BUILD_DIR)/jfr/TtyLogEvent.class
JFR_EVENT_BYTES = $(BUILD_DIR)/tty_log_event_bytes.h

WS_HANDSHAKE_TEST = $(BUILD_DIR)/ws_handshake_test

TEST_PROGRAMS = Test GcLogTest StressTtyTest TtyDemo OverheadBench
TEST_CLASSES  = $(patsubst %,$(BUILD_DIR)/%.class,$(TEST_PROGRAMS))

# java with the test programs on the class path
JAVA_TEST = java -cp $(CURDIR)/$(BUILD_DIR)

# Unique scratch root for this make invocation (see HP_TMP_ROOT in common.mk).
SCRATCH := $(call HP_TMP_ROOT,tty-capture)
# Start a recipe line in a fresh, empty scratch dir named after the target.
IN_SCRATCH = rm -rf $(SCRATCH)/$@ && mkdir -p $(SCRATCH)/$@ && cd $(SCRATCH)/$@
# First gz capture in the current directory (empty if none).
FIRST_GZ = $$(ls log_file_*.gz 2>/dev/null | head -1)

.PHONY: all clean test check check-all demo demo-compressor demo-ws demo-jfr \
        check-compressor check-compressor-skip check-compressor-path check-compressor-ul \
        check-compressor-options check-ws check-ws-handshake check-ws-options \
        check-jfr check-jfr-ul check-jfr-options \
        bench-overhead bench-renaissance bench-matrix

all: $(AGENTS) $(TEST_CLASSES) $(WS_HANDSHAKE_TEST)

$(BUILD_DIR) $(BUILD_DIR)/jfr:
	mkdir -p $@

# ── Agents ────────────────────────────────────────────────────────────────────

$(TARGET_COMPRESSOR): agents/compressor/tty_compressor.cpp $(COMMON_H) $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(TARGET_WS): agents/ws/tty_ws.cpp agents/ws/ws_handshake.h $(COMMON_H) $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(TARGET_JFR): agents/jfr/tty_jfr.cpp $(JFR_EVENT_BYTES) $(COMMON_H) $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(JFR_EVENT_CLASS): agents/jfr/TtyLogEvent.java | $(BUILD_DIR)/jfr
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR)/jfr $<

# Portable replacement for `xxd -i` (od is POSIX; xxd is often missing on Linux).
$(JFR_EVENT_BYTES): $(JFR_EVENT_CLASS)
	{ echo '// Generated from agents/jfr/TtyLogEvent.java by the Makefile. Do not edit.'; \
	  echo 'static const uint8_t kTtyLogEventClass[] = {'; \
	  od -An -v -tx1 $< | sed -e 's/[0-9a-f][0-9a-f]/0x&,/g'; \
	  echo '};'; \
	  echo 'static const jsize kTtyLogEventClassLen = sizeof(kTtyLogEventClass);'; } > $@

# Compatibility alias: the repo-root `make tidy` asks for the header by its
# old in-tree name; it now lives in build/ (tty_jfr.cpp includes it relatively).
.PHONY: agents/jfr/tty_log_event_bytes.h
agents/jfr/tty_log_event_bytes.h: $(JFR_EVENT_BYTES)

$(WS_HANDSHAKE_TEST): agents/ws/ws_handshake_test.cpp agents/ws/ws_handshake.h | $(BUILD_DIR)
	$(CXX) -std=c++20 -O1 -Wall -I$(CURDIR) -o $@ $<

$(BUILD_DIR)/%.class: test/%.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) $<

# ── Demos (interactive, no assertions) ────────────────────────────────────────

demo: demo-compressor demo-jfr

demo-compressor: $(TARGET_COMPRESSOR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=verbose -XX:+PrintCompilation Test \
	   >/dev/null && \
	 echo "--- first 10 captured lines (gunzip -c $(SCRATCH)/$@/log_file_*.gz) ---" && \
	 gunzip -c log_file_*.gz | head -10

demo-jfr: $(TARGET_JFR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_JFR)=verbose \
	   -XX:StartFlightRecording=filename=out.jfr -XX:+PrintCompilation Test >/dev/null && \
	 echo "--- jfr print --events me.bechberger.TtyLog $(SCRATCH)/$@/out.jfr ---" && \
	 jfr print --events me.bechberger.TtyLog out.jfr | head -20

# Runs until you press Ctrl-C; open http://localhost:7655 while it runs.
demo-ws: $(TARGET_WS) $(BUILD_DIR)/TtyDemo.class
	$(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_WS)=verbose,logdir=/tmp \
	  -XX:+PrintCompilation TtyDemo

# ── Checks ────────────────────────────────────────────────────────────────────

test: check

check: check-compressor check-ws-handshake check-ws check-jfr
	@[ -n "$(SCRATCH)" ] && rm -rf "$(SCRATCH)"
	@echo "PASS: tty-capture"

check-all: check check-compressor-skip check-compressor-path check-compressor-ul \
           check-compressor-options check-ws-options check-jfr-ul check-jfr-options
	@[ -n "$(SCRATCH)" ] && rm -rf "$(SCRATCH)"
	@echo "PASS: tty-capture (all checks)"

# PrintCompilation output lands in a valid gzip in the cwd; verbose mode logs
# the revert at VMDeath.
check-compressor: $(TARGET_COMPRESSOR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 out=$$($(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=verbose \
	          -XX:+PrintCompilation Test 2>&1) || { echo "$$out"; echo "FAIL: $@ (jvm exit)"; exit 1; }; \
	 gz=$(FIRST_GZ); \
	 [ -n "$$gz" ] || { echo "$$out"; echo "FAIL: $@ (no log_file_*.gz)"; exit 1; }; \
	 gunzip -t "$$gz" || { echo "FAIL: $@ (corrupt gzip)"; exit 1; }; \
	 n=$$(gunzip -c "$$gz" | grep -c '::'); \
	 [ "$$n" -gt 0 ] || { echo "FAIL: $@ (no PrintCompilation lines in $$gz)"; exit 1; }; \
	 echo "$$out" | grep -q 'patch reverted and log closed' \
	   || { echo "$$out"; echo "FAIL: $@ (no revert message)"; exit 1; }; \
	 echo "PASS: $@ ($$n compile lines)"

# skip_original_write: the console stays silent, the capture does not.
check-compressor-skip: $(TARGET_COMPRESSOR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 out=$$($(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=skip_original_write \
	          -XX:+PrintCompilation Test 2>&1); \
	 if echo "$$out" | grep -q '::'; then echo "FAIL: $@ (compile lines on console)"; exit 1; fi; \
	 gunzip -c $(FIRST_GZ) | grep -q '::' || { echo "FAIL: $@ (nothing captured)"; exit 1; }; \
	 echo "PASS: $@"

# path=<file>.gz writes exactly that file; logdir=<dir> a timestamped file there.
check-compressor-path: $(TARGET_COMPRESSOR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && mkdir logs && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=path=exact.gz \
	   -XX:+PrintCompilation Test >/dev/null 2>&1; \
	 [ -s exact.gz ] || { echo "FAIL: $@ (path=exact.gz not written)"; exit 1; }; \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=logdir=logs \
	   -XX:+PrintCompilation Test >/dev/null 2>&1; \
	 ls logs | grep -qE '^log_file_[0-9]{8}_[0-9]{6}_[0-9]+\.gz$$' \
	   || { echo "FAIL: $@ (logdir= file missing or badly named)"; exit 1; }; \
	 echo "PASS: $@"

# capture_ul: -Xlog:gc output on stdout ends up in the gz.
check-compressor-ul: $(TARGET_COMPRESSOR) $(BUILD_DIR)/GcLogTest.class
	@$(IN_SCRATCH) && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=capture_ul -Xlog:gc GcLogTest \
	   >/dev/null 2>&1; \
	 gunzip -c $(FIRST_GZ) | grep -q 'GC(' || { echo "FAIL: $@ (no GC lines captured)"; exit 1; }; \
	 echo "PASS: $@"

# Bad options fail startup with a message naming the option.
check-compressor-options: $(TARGET_COMPRESSOR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 for opt in typo_xyz logdir= path= port=8080; do \
	   out=$$($(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_COMPRESSOR)=$$opt Test 2>&1) \
	     && { echo "FAIL: $@ ($$opt accepted)"; exit 1; }; \
	   echo "$$out" | grep -q "'$$opt'" || { echo "$$out"; echo "FAIL: $@ ($$opt not named)"; exit 1; }; \
	 done; \
	 echo "PASS: $@"

check-ws-handshake: $(WS_HANDSHAKE_TEST)
	@$(WS_HANDSHAKE_TEST)

# The ws agent writes the same gz backup as tty_compressor (streaming itself
# is covered by the pytest suite, which talks WebSocket to the agent).
check-ws: $(TARGET_WS) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 port=$$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'); \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_WS)=port=$$port -XX:+PrintCompilation Test \
	   >/dev/null 2>&1 || { echo "FAIL: $@ (jvm exit)"; exit 1; }; \
	 gunzip -c $(FIRST_GZ) | grep -q '::' || { echo "FAIL: $@ (no gz backup)"; exit 1; }; \
	 echo "PASS: $@"

check-ws-options: $(TARGET_WS) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 for opt in port=0 port=65536 port=abc port= badopt; do \
	   out=$$($(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_WS)=$$opt Test 2>&1) \
	     && { echo "FAIL: $@ ($$opt accepted)"; exit 1; }; \
	   echo "$$out" | grep -q "'$$opt'" || { echo "$$out"; echo "FAIL: $@ ($$opt not named)"; exit 1; }; \
	 done; \
	 echo "PASS: $@"

# PrintCompilation lines show up as me.bechberger.TtyLog events.
check-jfr: $(TARGET_JFR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_JFR) \
	   -XX:StartFlightRecording=filename=out.jfr -XX:+PrintCompilation Test >/dev/null 2>&1 \
	   || { echo "FAIL: $@ (jvm exit)"; exit 1; }; \
	 n=$$(jfr print --events me.bechberger.TtyLog out.jfr | grep -c 'message = .*::'); \
	 [ "$$n" -gt 0 ] || { echo "FAIL: $@ (no TtyLog events with compile lines)"; exit 1; }; \
	 echo "PASS: $@ ($$n events)"

# capture_ul: -Xlog:gc lines become events with area "gc" and a level.
check-jfr-ul: $(TARGET_JFR) $(BUILD_DIR)/GcLogTest.class
	@$(IN_SCRATCH) && \
	 $(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_JFR)=capture_ul \
	   -XX:StartFlightRecording=filename=out.jfr -Xlog:gc GcLogTest >/dev/null 2>&1; \
	 jfr print --events me.bechberger.TtyLog out.jfr > events.txt; \
	 grep -q 'area = "gc"' events.txt && grep -q 'level = "info"' events.txt \
	   || { head -40 events.txt; echo "FAIL: $@ (no gc/info events)"; exit 1; }; \
	 echo "PASS: $@"

check-jfr-options: $(TARGET_JFR) $(BUILD_DIR)/Test.class
	@$(IN_SCRATCH) && \
	 for opt in badopt logdir=/tmp port=1; do \
	   out=$$($(JAVA_TEST) -agentpath:$(CURDIR)/$(TARGET_JFR)=$$opt Test 2>&1) \
	     && { echo "FAIL: $@ ($$opt accepted)"; exit 1; }; \
	   echo "$$out" | grep -q "'$$opt'" || { echo "$$out"; echo "FAIL: $@ ($$opt not named)"; exit 1; }; \
	 done; \
	 echo "PASS: $@"

# ── Benchmarks ────────────────────────────────────────────────────────────────

bench-overhead: $(TARGET_COMPRESSOR) $(BUILD_DIR)/OverheadBench.class
	bash bench/measure_overhead.sh

bench-renaissance: $(TARGET_COMPRESSOR)
	bash bench/run_renaissance.sh

bench-matrix: $(TARGET_COMPRESSOR) $(BUILD_DIR)/GcLogTest.class
	bash bench/test_matrix.sh

clean:
	rm -rf $(BUILD_DIR)
