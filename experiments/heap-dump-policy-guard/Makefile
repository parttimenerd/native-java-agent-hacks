include ../../common.mk

TARGETS = libheap_dump_policy_guard.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dump_policy_guard.$(LIB_EXT): heap_dump_policy_guard.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dump_policy_guard.$(LIB_EXT) Demo.class
	@echo "=== heap-dump-policy-guard: HeapDumpDCmd::execute vtable patch ==="
	java -agentpath:$(CURDIR)/libheap_dump_policy_guard.$(LIB_EXT) -cp . Demo 2>&1

check: libheap_dump_policy_guard.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libheap_dump_policy_guard.$(LIB_EXT) -cp . Demo > /tmp/hdpg_out.txt 2>&1 \
	  || { cat /tmp/hdpg_out.txt; echo "FAIL: heap-dump-policy-guard (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/hdpg_out.txt \
	  && grep -q "blocked GC.heap_dump seq=1 source=AttachAPI" /tmp/hdpg_out.txt \
	  && echo "PASS: heap-dump-policy-guard" \
	  || { cat /tmp/hdpg_out.txt; echo "FAIL: heap-dump-policy-guard"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class