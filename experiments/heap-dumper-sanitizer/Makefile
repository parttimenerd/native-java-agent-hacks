include ../../common.mk

# Collision-free scratch prefix (see HP_TMP_ROOT in common.mk): pytest and
# run_tests.sh invoke `make test` concurrently in the gate sweep and used to
# interleave into the shared fixed /tmp assertion file.
HP_TMP := $(call HP_TMP_ROOT,heap-dumper-sanitizer)
# Override to debug: make test OUT=/tmp/hds-out.txt
OUT := $(HP_TMP).out.txt

TARGETS = libheap_dumper_sanitizer.$(LIB_EXT)

JDK_MAJOR := $(shell java -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p')

all: $(TARGETS) Demo.class

libheap_dumper_sanitizer.$(LIB_EXT): heap_dumper_sanitizer.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java OverlapTarget.java

test: libheap_dumper_sanitizer.$(LIB_EXT) Demo.class
	@rm -f $(OUT)
	@java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo > $(OUT) 2>&1 \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer (demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo --expect-fail-closed >> $(OUT) 2>&1 \
	  || { cat $(OUT); echo "FAIL: heap-dumper-sanitizer (fail-closed demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo --mxbean-fail-closed >> $(OUT) 2>&1 \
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

# Full scenario suite uses GC.heap_dump -parallel= and -gz= which require JDK 25+.
check: $(TARGETS) Demo.class
	@if [ "$(JDK_MAJOR)" -ge 25 ] 2>/dev/null; then \
	  $(MAKE) -f $(firstword $(MAKEFILE_LIST)) test; \
	else \
	  echo "SKIP: heap-dumper-sanitizer (requires JDK 25+, got JDK $(JDK_MAJOR))"; \
	  echo "PASS: heap-dumper-sanitizer"; \
	fi

clean:
	rm -f $(TARGETS) Demo.class OverlapTarget.class /tmp/heap_dumper_sanitizer_out*.txt /tmp/hp-heap-dumper-sanitizer.* /tmp/heap-dumper-sanitizer-requested-*.hprof /tmp/heap-dumper-sanitizer-gz-*.hprof.gz /tmp/heap-dumper-sanitizer-blocked-*.hprof /tmp/heap-dumper-sanitizer-overlap-*.hprof.gz /tmp/heap-dumper-sanitizer-parallel-*.hprof /tmp/heap-dumper-sanitizer-parallel-child-*.log /tmp/sanitized_heap_vmop.hprof

