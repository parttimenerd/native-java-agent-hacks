include ../common.mk
override CXXFLAGS := $(subst -std=c++17,-std=c++20,$(CXXFLAGS)) -I$(CURDIR)
LDFLAGS += -lz

# ── Source paths ──────────────────────────────────────────────────────────────

SRC_COMPRESSOR = agents/compressor/tty_compressor.cpp
SRC_WS         = agents/ws/tty_ws.cpp
SRC_JFR        = agents/jfr/tty_jfr.cpp
SRC_JFR_EVENT  = agents/jfr/TtyLogEvent.java
COMMON_H       = agents/common/agent_common.h

TEST_DIR = test

# ── Output artefacts ──────────────────────────────────────────────────────────

TARGET          = libtty_compressor.$(LIB_EXT)
TARGET_WS       = libtty_ws.$(LIB_EXT)
TARGET_JFR      = libtty_jfr.$(LIB_EXT)
JFR_EVENT_BYTES = agents/jfr/tty_log_event_bytes.h

# ── Phony targets ─────────────────────────────────────────────────────────────

.PHONY: all clean \
        test test-ws test-jfr test-silent demo-ws \
        check check-all \
        check-verbose check-logdir check-path-gz check-file-alias \
        check-skip check-unknown-opt check-empty-path check-empty-logdir \
        check-pid check-stress check-gz-content \
        check-gc-tty check-gc-ul-not-captured check-no-flags-empty \
        check-stats check-soft-install \
        check-ws check-ws-verbose check-ws-port check-ws-unknown-opt \
        check-ws-gz check-ws-skip \
        check-jfr check-jfr-verbose check-jfr-unknown-opt \
        check-jfr-skip check-jfr-soft-install check-jfr-ul \
        bench-overhead bench-renaissance bench-matrix

all: $(TARGET) $(TARGET_WS) $(TARGET_JFR) \
     $(TEST_DIR)/Test.class $(TEST_DIR)/GcLogTest.class

# ── Agent builds ──────────────────────────────────────────────────────────────

$(TARGET): $(SRC_COMPRESSOR) $(COMMON_H) $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ifeq ($(UNAME_S),Darwin)
WS_LDFLAGS = -framework CoreFoundation
else
WS_LDFLAGS = -lssl -lcrypto
endif

$(TARGET_WS): $(SRC_WS) $(COMMON_H) $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(WS_LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(TARGET_JFR): $(SRC_JFR) $(COMMON_H) $(HOTPATCH_H) $(JFR_EVENT_BYTES)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

# ── Java: JFR event class and embedded header ────────────────────────────────

agents/jfr/TtyLogEvent.class: $(SRC_JFR_EVENT)
	javac $(JAVAC_FLAGS) -d agents/jfr $<

$(JFR_EVENT_BYTES): agents/jfr/TtyLogEvent.class
	xxd -i $< \
	  | sed -e 's/^unsigned char [^[]*\[\]/static const uint8_t kTtyLogEventClass[]/' \
	        -e 's/^unsigned int [^=]*= /static const jsize kTtyLogEventClassLen = /' \
	        > $@
	@echo "Generated: $@"

# ── Java: test programs ───────────────────────────────────────────────────────

$(TEST_DIR)/%.class: $(TEST_DIR)/%.java
	javac $(JAVAC_FLAGS) -d $(TEST_DIR) $<

TEST_CP = -cp $(CURDIR)/$(TEST_DIR)

# ── Interactive targets ───────────────────────────────────────────────────────

test: $(TARGET) $(TEST_DIR)/Test.class
	java -agentpath:$(CURDIR)/$(TARGET)=verbose \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test 2>&1; \
	gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	[ -n "$$gz" ] && ls -lh "$$gz" && \
	  echo "--- first 10 lines ---" && \
	  gunzip -c "$$gz" | head -10 || true; \
	rm -f log_file_*.gz

test-ws: $(TARGET_WS) $(TEST_DIR)/Test.class
	java -agentpath:$(CURDIR)/$(TARGET_WS)=verbose \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test 2>&1; \
	gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	[ -n "$$gz" ] && ls -lh "$$gz" || true; \
	rm -f log_file_*.gz

test-jfr: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@rm -f tty_jfr_test.jfr
	java -agentpath:$(CURDIR)/$(TARGET_JFR)=verbose \
	     -XX:StartFlightRecording=filename=$(CURDIR)/tty_jfr_test.jfr,dumponexit=true \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test 2>&1
	@echo "--- JFR events (me.bechberger.TtyLog) ---"
	jfr print --events me.bechberger.TtyLog tty_jfr_test.jfr | head -30

test-silent: $(TARGET) $(TEST_DIR)/Test.class
	java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test 2>&1; \
	rm -f log_file_*.gz

demo-ws: $(TARGET_WS) $(TEST_DIR)/TtyDemo.class
	java -agentpath:$(CURDIR)/$(TARGET_WS)=verbose \
	     -XX:+PrintCompilation -Xlog:gc::tty \
	     $(TEST_CP) TtyDemo

# ════════════════════════════════════════════════════════════════════════════════
# CI checks — tty_compressor ($(TARGET))
# ════════════════════════════════════════════════════════════════════════════════

# Basic: gz file written, bytes > 0, compile lines present.
check: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check (no gz written)"; exit 1; }; \
	 bytes=$$(gunzip -c "$$gz" | wc -c | tr -d ' '); \
	 lines=$$(gunzip -c "$$gz" | grep -c '::' || true); \
	 [ "$$bytes" -gt 0 ] && [ "$$lines" -gt 0 ] \
	   && echo "PASS: check ($$gz: $$bytes bytes, $$lines compile lines)" \
	   || { echo "FAIL: check ($$bytes bytes, $$lines compile lines)"; exit 1; }; \
	 rm -f "$$gz"

# verbose emits [tty-compressor] to stderr.
check-verbose: $(TARGET) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET)=verbose \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 rm -f log_file_*.gz; \
	 echo "$$output" | grep -q '\[tty-compressor\]' \
	   && echo "PASS: check-verbose" \
	   || { echo "FAIL: check-verbose ([tty-compressor] absent)"; exit 1; }

# verbose output includes stats line.
check-stats: $(TARGET) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET)=verbose \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 rm -f log_file_*.gz; \
	 echo "$$output" | grep -q 'write(s)' \
	   && echo "PASS: check-stats" \
	   || { echo "FAIL: check-stats (stats line absent from verbose output)"; exit 1; }

# logdir= places file in the specified directory.
check-logdir: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f /tmp/log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=logdir=/tmp \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@gz=$$(ls -t /tmp/log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] \
	   && echo "PASS: check-logdir ($$gz)" \
	   || { echo "FAIL: check-logdir (no file in /tmp)"; exit 1; }; \
	 rm -f "$$gz"

# path=foo.gz creates that exact file.
check-path-gz: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f /tmp/tty_check_path.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=path=/tmp/tty_check_path.gz \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@[ -f /tmp/tty_check_path.gz ] \
	   && echo "PASS: check-path-gz" \
	   || { echo "FAIL: check-path-gz"; exit 1; }
	@rm -f /tmp/tty_check_path.gz

# file= is an alias for path=.
check-file-alias: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f /tmp/tty_check_alias.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=file=/tmp/tty_check_alias.gz \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@[ -f /tmp/tty_check_alias.gz ] \
	   && echo "PASS: check-file-alias" \
	   || { echo "FAIL: check-file-alias"; exit 1; }
	@rm -f /tmp/tty_check_alias.gz

# skip_original_write: compile lines must not appear on stderr.
check-skip: $(TARGET) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET)=skip_original_write \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 rm -f log_file_*.gz; \
	 if echo "$$output" | grep -q '::'; then \
	     echo "FAIL: check-skip (compile lines leaked to stderr)"; exit 1; \
	 else \
	     echo "PASS: check-skip"; \
	 fi

# Unknown option → non-zero JVM exit.
check-unknown-opt: $(TARGET) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET)=typo_xyz \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 [ "$$ret" -ne 0 ] \
	   && echo "PASS: check-unknown-opt (exit $$ret)" \
	   || { echo "FAIL: check-unknown-opt (expected non-zero)"; exit 1; }

# Empty path= → non-zero JVM exit.
check-empty-path: $(TARGET) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET)=path= \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 [ "$$ret" -ne 0 ] \
	   && echo "PASS: check-empty-path (exit $$ret)" \
	   || { echo "FAIL: check-empty-path (expected non-zero)"; exit 1; }

# Empty logdir= → non-zero JVM exit.
check-empty-logdir: $(TARGET) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET)=logdir= \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 [ "$$ret" -ne 0 ] \
	   && echo "PASS: check-empty-logdir (exit $$ret)" \
	   || { echo "FAIL: check-empty-logdir (expected non-zero)"; exit 1; }

# Filename matches log_file_YYYYMMDD_HHMMSS_PID.gz.
check-pid: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check-pid (no gz)"; exit 1; }; \
	 echo "$$gz" | grep -qE 'log_file_[0-9]{8}_[0-9]{6}_[0-9]+\.gz' \
	   && echo "PASS: check-pid ($$gz)" \
	   || { echo "FAIL: check-pid (bad pattern: $$gz)"; exit 1; }; \
	 rm -f "$$gz"

# No tty output → no gz file left on disk.
check-no-flags-empty: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=soft_install \
	     -Xlog:disable $(TEST_CP) Test >/dev/null 2>&1 || true
	@count=$$(ls log_file_*.gz 2>/dev/null | wc -l | tr -d ' '); \
	 [ "$$count" -eq 0 ] \
	   && echo "PASS: check-no-flags-empty (no orphan gz)" \
	   || { echo "FAIL: check-no-flags-empty ($$count gz file(s) left)"; exit 1; }

# soft_install: JVM exits 0 even if hook fails (force failure via bad vtable check).
check-soft-install: $(TARGET) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET)=soft_install \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 rm -f log_file_*.gz; \
	 [ "$$ret" -eq 0 ] \
	   && echo "PASS: check-soft-install (exit 0)" \
	   || { echo "FAIL: check-soft-install (got exit $$ret)"; exit 1; }

# Heavy JIT stress test (StressTtyTest).
check-stress: $(TARGET) $(TEST_DIR)/StressTtyTest.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) StressTtyTest >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check-stress (no gz)"; exit 1; }; \
	 bytes=$$(gunzip -c "$$gz" | wc -c | tr -d ' '); \
	 [ "$$bytes" -gt 2000 ] \
	   && echo "PASS: check-stress ($$gz: $$bytes bytes)" \
	   || { echo "FAIL: check-stress (only $$bytes bytes)"; exit 1; }; \
	 rm -f "$$gz"

# The gz is a valid archive with readable content.
check-gz-content: $(TARGET) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test \
	     >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check-gz-content (no gz)"; exit 1; }; \
	 gunzip -t "$$gz" \
	   || { echo "FAIL: check-gz-content (invalid gzip)"; exit 1; }; \
	 first=$$(gunzip -c "$$gz" | head -1); \
	 [ -n "$$first" ] \
	   && echo "PASS: check-gz-content ($$first)" \
	   || { echo "FAIL: check-gz-content (empty content)"; exit 1; }; \
	 rm -f "$$gz"

# -XX:+PrintCompilation lines from JIT-heavy GcLogTest appear in the captured gz.
check-gc-tty: $(TARGET) $(TEST_DIR)/GcLogTest.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET) \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) GcLogTest >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check-gc-tty (no gz)"; exit 1; }; \
	 gunzip -c "$$gz" | grep -q '::' \
	   && echo "PASS: check-gc-tty (JIT compilation lines captured)" \
	   || { echo "FAIL: check-gc-tty (no compilation content in gz)"; exit 1; }; \
	 rm -f "$$gz"

# -Xlog:gc:stdout does NOT appear in the gz (goes through UL, not tty).
check-gc-ul-not-captured: $(TARGET) $(TEST_DIR)/GcLogTest.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET)=skip_original_write \
	     -Xlog:gc:stdout \
	     $(TEST_CP) GcLogTest >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 if [ -z "$$gz" ]; then \
	     echo "PASS: check-gc-ul-not-captured (no gz, UL not captured)"; \
	 else \
	     if gunzip -c "$$gz" | grep -qi 'gc\|heap\|pause'; then \
	         echo "FAIL: check-gc-ul-not-captured (GC content leaked into gz)"; \
	         rm -f "$$gz"; exit 1; \
	     else \
	         echo "PASS: check-gc-ul-not-captured (gz empty of GC content)"; \
	         rm -f "$$gz"; \
	     fi; \
	 fi

# ════════════════════════════════════════════════════════════════════════════════
# CI checks — tty_ws ($(TARGET_WS))
# ════════════════════════════════════════════════════════════════════════════════

# Basic: agent loads, gz backup written.
check-ws: $(TARGET_WS) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET_WS) \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] \
	   && echo "PASS: check-ws (gz backup written: $$gz)" \
	   || { echo "FAIL: check-ws (no gz written)"; exit 1; }; \
	 rm -f "$$gz"

# verbose emits [tty-ws] to stderr.
check-ws-verbose: $(TARGET_WS) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET_WS)=verbose \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 rm -f log_file_*.gz; \
	 echo "$$output" | grep -q '\[tty-ws\]' \
	   && echo "PASS: check-ws-verbose" \
	   || { echo "FAIL: check-ws-verbose ([tty-ws] absent)"; exit 1; }

# HTTP server responds on the configured port.
check-ws-port: $(TARGET_WS) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET_WS)=port=17655 \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test >/dev/null 2>&1 &
	@JVM_PID=$$!; \
	 sleep 0.8; \
	 result=$$(curl -sf --max-time 2 http://localhost:17655/ 2>/dev/null | head -c 20); \
	 wait "$$JVM_PID" 2>/dev/null || true; \
	 rm -f log_file_*.gz; \
	 [ -n "$$result" ] \
	   && echo "PASS: check-ws-port (HTTP response received)" \
	   || { echo "FAIL: check-ws-port (no response on :17655)"; exit 1; }

# skip_original_write: compile lines absent from stderr.
check-ws-skip: $(TARGET_WS) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET_WS)=skip_original_write \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 rm -f log_file_*.gz; \
	 if echo "$$output" | grep -q '::'; then \
	     echo "FAIL: check-ws-skip (compile lines leaked)"; exit 1; \
	 else \
	     echo "PASS: check-ws-skip"; \
	 fi

# Unknown option → non-zero JVM exit.
check-ws-unknown-opt: $(TARGET_WS) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET_WS)=badopt \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 [ "$$ret" -ne 0 ] \
	   && echo "PASS: check-ws-unknown-opt (exit $$ret)" \
	   || { echo "FAIL: check-ws-unknown-opt (expected non-zero)"; exit 1; }

# gz backup has content.
check-ws-gz: $(TARGET_WS) $(TEST_DIR)/Test.class
	@rm -f log_file_*.gz
	@java -agentpath:$(CURDIR)/$(TARGET_WS) \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test >/dev/null 2>&1 || true
	@gz=$$(ls -t log_file_*.gz 2>/dev/null | head -1); \
	 [ -n "$$gz" ] || { echo "FAIL: check-ws-gz (no gz)"; exit 1; }; \
	 gunzip -t "$$gz" \
	   && echo "PASS: check-ws-gz (valid gzip backup)" \
	   || { echo "FAIL: check-ws-gz (corrupt gzip)"; exit 1; }; \
	 rm -f "$$gz"

# ════════════════════════════════════════════════════════════════════════════════
# CI checks — tty_jfr ($(TARGET_JFR))
# ════════════════════════════════════════════════════════════════════════════════

# Basic: JFR recording contains TtyLog events.
check-jfr: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@rm -f _check_jfr.jfr
	@java -agentpath:$(CURDIR)/$(TARGET_JFR) \
	     -XX:StartFlightRecording=filename=$(CURDIR)/_check_jfr.jfr,dumponexit=true \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test >/dev/null 2>&1 || true
	@[ -f _check_jfr.jfr ] || { echo "FAIL: check-jfr (no .jfr file)"; exit 1; }
	@events=$$(jfr print --events me.bechberger.TtyLog _check_jfr.jfr 2>/dev/null \
	            | grep -c 'me.bechberger.TtyLog' || true); \
	 rm -f _check_jfr.jfr; \
	 [ "$$events" -gt 0 ] \
	   && echo "PASS: check-jfr ($$events TtyLog events)" \
	   || { echo "FAIL: check-jfr (0 events in recording)"; exit 1; }

# verbose emits [tty-jfr] to stderr.
check-jfr-verbose: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET_JFR)=verbose \
	     -XX:StartFlightRecording=filename=$(CURDIR)/_chk_verbose.jfr,dumponexit=true \
	     -XX:+PrintCompilation -Xlog:disable \
	     $(TEST_CP) Test 2>&1); \
	 rm -f _chk_verbose.jfr; \
	 echo "$$output" | grep -q '\[tty-jfr\]' \
	   && echo "PASS: check-jfr-verbose" \
	   || { echo "FAIL: check-jfr-verbose ([tty-jfr] absent)"; exit 1; }

# Unknown option → non-zero JVM exit.
check-jfr-unknown-opt: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET_JFR)=badopt \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 [ "$$ret" -ne 0 ] \
	   && echo "PASS: check-jfr-unknown-opt (exit $$ret)" \
	   || { echo "FAIL: check-jfr-unknown-opt (expected non-zero)"; exit 1; }

# skip_original_write: JFR still records events but tty output suppressed.
check-jfr-skip: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@output=$$(java -agentpath:$(CURDIR)/$(TARGET_JFR)=skip_original_write \
	     -XX:+PrintCompilation -Xlog:disable $(TEST_CP) Test 2>&1); \
	 if echo "$$output" | grep -v '^\[' | grep -q '::'; then \
	     echo "FAIL: check-jfr-skip (compile lines leaked to stderr)"; exit 1; \
	 else \
	     echo "PASS: check-jfr-skip"; \
	 fi

# soft_install: agent loads without error even when hooks may fail.
check-jfr-soft-install: $(TARGET_JFR) $(TEST_DIR)/Test.class
	@java -agentpath:$(CURDIR)/$(TARGET_JFR)=soft_install \
	     -XX:StartFlightRecording=filename=$(CURDIR)/_chk_jfr_soft.jfr,dumponexit=true \
	     $(TEST_CP) Test >/dev/null 2>&1; ret=$$?; \
	 rm -f _chk_jfr_soft.jfr; \
	 [ "$$ret" -eq 0 ] \
	   && echo "PASS: check-jfr-soft-install (exit 0)" \
	   || { echo "FAIL: check-jfr-soft-install (got exit $$ret)"; exit 1; }

# capture_ul: -Xlog:gc UL output appears as TtyLog events when opt-in.
check-jfr-ul: $(TARGET_JFR) $(TEST_DIR)/GcLogTest.class
	@rm -f _chk_jfr_ul.jfr
	@java -agentpath:$(CURDIR)/$(TARGET_JFR)=capture_ul \
	     -XX:StartFlightRecording=filename=$(CURDIR)/_chk_jfr_ul.jfr,dumponexit=true \
	     -Xlog:gc:stdout -Xmx64m \
	     $(TEST_CP) GcLogTest >/dev/null 2>&1 || true
	@[ -f _chk_jfr_ul.jfr ] || { echo "FAIL: check-jfr-ul (no .jfr file)"; exit 1; }
	@events=$$(jfr print --events me.bechberger.TtyLog _chk_jfr_ul.jfr 2>/dev/null \
	            | grep -ci 'gc\|heap\|pause' || true); \
	 rm -f _chk_jfr_ul.jfr; \
	 [ "$$events" -gt 0 ] \
	   && echo "PASS: check-jfr-ul ($$events GC events captured)" \
	   || { echo "FAIL: check-jfr-ul (no GC events in recording)"; exit 1; }

# ════════════════════════════════════════════════════════════════════════════════
# check-all: runs every CI check
# ════════════════════════════════════════════════════════════════════════════════

check-all: \
    check check-verbose check-stats check-logdir \
    check-path-gz check-file-alias check-skip \
    check-unknown-opt check-empty-path check-empty-logdir \
    check-pid check-no-flags-empty check-soft-install \
    check-stress check-gz-content check-gc-tty check-gc-ul-not-captured \
    check-ws check-ws-verbose check-ws-skip check-ws-unknown-opt check-ws-gz \
    check-jfr check-jfr-verbose check-jfr-unknown-opt \
    check-jfr-skip check-jfr-soft-install check-jfr-ul
	@echo ""
	@echo "═══════════════════════════════════"
	@echo "   ALL CHECKS PASSED"
	@echo "═══════════════════════════════════"

# ── Benchmarks ────────────────────────────────────────────────────────────────

bench-overhead: $(TARGET) $(TEST_DIR)/OverheadBench.class
	bash bench/measure_overhead.sh

bench-renaissance: $(TARGET)
	bash bench/run_renaissance.sh

bench-matrix: $(TARGET) $(TARGET_WS) $(TARGET_JFR)
	bash bench/test_matrix.sh

# ── Clean ─────────────────────────────────────────────────────────────────────

clean:
	rm -f $(TARGET) $(TARGET_WS) $(TARGET_JFR) $(JFR_EVENT_BYTES) \
	      agents/jfr/TtyLogEvent.class \
	      $(TEST_DIR)/*.class \
	      log_file_*.gz _check_jfr.jfr _chk_verbose.jfr \
	      tty_jfr_test.jfr hs_err_pid*.log *.jfr
