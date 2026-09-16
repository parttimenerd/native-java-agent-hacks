include ../../common.mk

TARGETS = libheap_dump_redactor.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dump_redactor.$(LIB_EXT): heap_dump_redactor.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dump_redactor.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libheap_dump_redactor.$(LIB_EXT) -cp . Demo > /tmp/heap_dump_redactor_out.txt 2>&1 \
	  || { cat /tmp/heap_dump_redactor_out.txt; echo "FAIL: heap-dump-redactor (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/heap_dump_redactor_out.txt \
	  && grep -q "HEAP-DUMP-REDACTOR redacted=1 requestedExists=false redactedExists=true hasMagic=true hasNote=true" /tmp/heap_dump_redactor_out.txt \
	  && grep -q "redacted GC.heap_dump seq=1 source=AttachAPI" /tmp/heap_dump_redactor_out.txt \
	  && cat /tmp/heap_dump_redactor_out.txt \
	  && echo "PASS: heap-dump-redactor" \
	  || { cat /tmp/heap_dump_redactor_out.txt; echo "FAIL: heap-dump-redactor"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/heap_dump_redactor_out.txt /tmp/heap-dump-redactor-requested.hprof /tmp/redacted_heap.hprof