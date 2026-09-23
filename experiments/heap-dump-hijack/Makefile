include ../../common.mk

TARGETS = libheap_dump_hijack.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dump_hijack.$(LIB_EXT): heap_dump_hijack.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dump_hijack.$(LIB_EXT) Demo.class
	@echo "=== heap-dump-hijack: HeapDumpDCmd::execute vtable patch ==="
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libheap_dump_hijack.$(LIB_EXT) -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -q 'HeapDumpDCmd::execute patched'; \
	printf '%s\n' "$$output" | grep -Eq 'intercepted GC.heap_dump request #[0-9]+'; \
	printf '%s\n' "$$output" | grep -q 'wrote fake HPROF header'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]+ dump\(s\) intercepted; patch reverted'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: heap-dump-hijack"

clean:
	rm -f $(TARGETS) Demo.class
