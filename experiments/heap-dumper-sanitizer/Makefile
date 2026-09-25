include ../../common.mk

TARGETS = libheap_dumper_sanitizer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dumper_sanitizer.$(LIB_EXT): heap_dumper_sanitizer.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java OverlapTarget.java

test: libheap_dumper_sanitizer.$(LIB_EXT) Demo.class
	@rm -f /tmp/heap_dumper_sanitizer_out.txt
	@java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo > /tmp/heap_dumper_sanitizer_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer (demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo --expect-fail-closed >> /tmp/heap_dumper_sanitizer_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer (fail-closed demo exit)"; exit 1; }
	@HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1 \
	  java -Ddemo.agent.path=$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo --mxbean-fail-closed >> /tmp/heap_dumper_sanitizer_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer (mxbean fail-closed demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "GZ-DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "MXBEAN-DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "OVERLAP-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "MIXED-OVERLAP-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "PARALLEL-DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "FAIL-CLOSED-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "MXBEAN-FAIL-CLOSED-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "OVERLAP-SCENARIO successCount=[12] failureCount=[01] attachRejected=(true|false) allSuccessesSanitized=true childSanitizedCount=[12] serializedOutcomeOkay=true aExit=[0-9]+ bExit=[0-9]+" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "MIXED-OVERLAP-SCENARIO mxSuccess=true jcmdSuccess=(true|false) jcmdAttachRejected=(true|false) jcmdBlockedWithoutFile=(true|false) mxSanitized=true jcmdSanitized=true childSanitizedCount=[12] expectedSessions=[12] serializedOutcomeOkay=true jcmdExit=[0-9]+" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "PARALLEL-SCENARIO jcmdExit=0 exists=true size=[1-9][0-9]* replyLooksReal=true secretPresent=false markerPresent=true stringsPresent=true writers=[2-9][0-9]* degradedFlushes=0 childZeroedArrays=[1-9][0-9]* multiWorker=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "FAIL-CLOSED-SCENARIO jcmdExit=[0-9]+ requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 zeroedBytes=0 claimedCreated=(true|false)" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "MXBEAN-FAIL-CLOSED-SCENARIO threw=true requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 zeroedBytes=0 failure=.*" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "MXBEAN-HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* arraySecretPresent=false ownerPresent=true markerPresent=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* replyLooksReal=true tokenPresent=(true|false) pinPresent=(true|false) arraySecretPresent=false ownerPresent=true aliasPresent=true markerPresent=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "GZ-HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* gzExists=true decompressedSize=[1-9][0-9]* replyLooksReal=true gzArraySecretPresent=false gzOwnerPresent=true gzAliasPresent=true counterScopeLooksRight=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "patched VM_HeapDumper::doit" /tmp/heap_dumper_sanitizer_out.txt \
	  && cat /tmp/heap_dumper_sanitizer_out.txt \
	  && echo "PASS: heap-dumper-sanitizer" \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class OverlapTarget.class /tmp/heap_dumper_sanitizer_out.txt /tmp/heap-dumper-sanitizer-requested-*.hprof /tmp/heap-dumper-sanitizer-gz-*.hprof.gz /tmp/heap-dumper-sanitizer-blocked-*.hprof /tmp/heap-dumper-sanitizer-overlap-*.hprof.gz /tmp/heap-dumper-sanitizer-parallel-*.hprof /tmp/heap-dumper-sanitizer-parallel-child-*.log /tmp/sanitized_heap_vmop.hprof
