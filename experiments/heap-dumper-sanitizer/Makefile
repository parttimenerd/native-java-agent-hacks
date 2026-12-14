include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix (see HP_TMP_ROOT in common.mk): pytest and
# run_tests.sh invoke `make test` concurrently in the gate sweep and used to
# interleave into the shared fixed /tmp assertion file.
HP_TMP := $(call HP_TMP_ROOT,heap-dumper-sanitizer)
# Override to debug: make test OUT=/tmp/hds-out.txt
OUT := $(HP_TMP).out.txt

LIB = $(BUILD_DIR)/libheap_dumper_sanitizer.$(LIB_EXT)
AGENT_HEADERS = slots.h hprof_scanner.h memory_probe.h
UNIT_TEST = $(BUILD_DIR)/hprof_scanner_test
CLASSES = $(BUILD_DIR)/Demo.class $(BUILD_DIR)/SecretApp.class

JDK_MAJOR := $(shell java -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p')

all: $(LIB) $(CLASSES) $(UNIT_TEST)

$(LIB): heap_dumper_sanitizer.cpp $(AGENT_HEADERS) $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

# Standalone (no JVM) unit test of the HPROF stream walker.
$(UNIT_TEST): hprof_scanner_test.cpp hprof_scanner.h | $(BUILD_DIR)
	$(CXX) -std=c++17 -O1 -Wall -o $@ $<

$(BUILD_DIR)/Demo.class: Demo.java OverlapTarget.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java OverlapTarget.java

$(BUILD_DIR)/SecretApp.class: SecretApp.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) SecretApp.java

unit-test: $(UNIT_TEST)
	./$(UNIT_TEST)

# Demo.java runs every scenario (plain / gz / MXBean / parallel / overlapping
# requests) in one JVM, then twice more with the flush patch forced to fail
# (fail-closed refusal via jcmd and via the MXBean).  The greps pin the
# reported outcomes.
test: unit-test $(LIB) $(CLASSES)
	@rm -f $(OUT)
	@java -Ddemo.agent.path=$(CURDIR)/$(LIB) -agentpath:$(CURDIR)/$(LIB) -cp $(BUILD_DIR) Demo > $(OUT) 2>&1 \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer (demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/$(LIB) -agentpath:$(CURDIR)/$(LIB) -cp $(BUILD_DIR) Demo --expect-fail-closed >> $(OUT) 2>&1 \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer (fail-closed demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/$(LIB) -agentpath:$(CURDIR)/$(LIB) -cp $(BUILD_DIR) Demo --mxbean-fail-closed >> $(OUT) 2>&1 \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer (mxbean fail-closed demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(OUT) \
	  && grep -q "GZ-DEMO-PASS" $(OUT) \
	  && grep -q "MXBEAN-DEMO-PASS" $(OUT) \
	  && grep -q "OVERLAP-PASS" $(OUT) \
	  && grep -q "MIXED-OVERLAP-PASS" $(OUT) \
	  && grep -q "PARALLEL-DEMO-PASS" $(OUT) \
	  && grep -q "FAIL-CLOSED-PASS" $(OUT) \
	  && grep -q "MXBEAN-FAIL-CLOSED-PASS" $(OUT) \
	  && grep -Eq "OVERLAP-SCENARIO (successCount=[12] failureCount=[01] attachRejected=(true|false) allSuccessesSanitized=true childSanitizedCount=[12] serializedOutcomeOkay=true aExit=[0-9]+ bExit=[0-9]+|skipped \(JDK < 25\))" $(OUT) \
	  && grep -Eq "MIXED-OVERLAP-SCENARIO (mxSuccess=true jcmdSuccess=(true|false) jcmdAttachRejected=(true|false) jcmdBlockedWithoutFile=(true|false) mxSanitized=true jcmdSanitized=true childSanitizedCount=[12] expectedSessions=[12] serializedOutcomeOkay=true jcmdExit=[0-9]+|skipped \(JDK < 25\))" $(OUT) \
	  && grep -Eq "PARALLEL-SCENARIO (jcmdExit=0 exists=true size=[1-9][0-9]* replyLooksReal=true secretPresent=false markerPresent=true stringsPresent=true writers=[2-9][0-9]* degradedFlushes=[0-9]+ childZeroedArrays=[1-9][0-9]* multiWorker=true|skipped \(JDK < 25\))" $(OUT) \
	  && grep -Eq "FAIL-CLOSED-SCENARIO jcmdExit=[0-9]+ requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 zeroedBytes=0 claimedCreated=(true|false)" $(OUT) \
	  && grep -Eq "MXBEAN-FAIL-CLOSED-SCENARIO threw=true requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 zeroedBytes=0 failure=.*" $(OUT) \
	  && grep -Eq "MXBEAN-HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* arraySecretPresent=false ownerPresent=true markerPresent=true" $(OUT) \
	  && grep -Eq "CHECK-REDACTED (exit=0 output=redacted|skipped)" $(OUT) \
	  && grep -Eq "HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* replyLooksReal=true tokenPresent=(true|false) pinPresent=(true|false) arraySecretPresent=false ownerPresent=true aliasPresent=true markerPresent=true" $(OUT) \
	  && grep -Eq "GZ-HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* gzExists=true decompressedSize=[1-9][0-9]* replyLooksReal=true gzArraySecretPresent=false gzOwnerPresent=true gzAliasPresent=true counterScopeLooksRight=true" $(OUT) \
	  && grep -q "patched VM_HeapDumper::doit" $(OUT) \
	  && cat $(OUT) \
	  && echo "PASS: heap-dumper-sanitizer" \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer"; exit 1; }
	@rm -f $(OUT)

# The scenario suite uses GC.heap_dump -parallel= and -gz=, which need JDK 25+.
check: all
	@if [ "$(JDK_MAJOR)" -ge 25 ] 2>/dev/null; then \
	  $(MAKE) -f $(firstword $(MAKEFILE_LIST)) test; \
	else \
	  ./$(UNIT_TEST) && \
	  echo "SKIP: heap-dumper-sanitizer JVM scenarios (requires JDK 25+, got JDK $(JDK_MAJOR))" && \
	  echo "PASS: heap-dumper-sanitizer"; \
	fi

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-heap-dumper-sanitizer.* /tmp/heap-dumper-sanitizer-requested-*.hprof \
	  /tmp/heap-dumper-sanitizer-gz-*.hprof.gz /tmp/heap-dumper-sanitizer-blocked-*.hprof \
	  /tmp/heap-dumper-sanitizer-overlap-*.hprof.gz /tmp/heap-dumper-sanitizer-parallel-*.hprof \
	  /tmp/heap-dumper-sanitizer-parallel-child-*.log

.PHONY: all unit-test test check clean
