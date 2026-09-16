include ../../common.mk

TARGETS = libheap_dumper_seam_probe.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dumper_seam_probe.$(LIB_EXT): heap_dumper_seam_probe.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dumper_seam_probe.$(LIB_EXT) Demo.class
	@rm -f /tmp/heap_dumper_seam_probe_out.txt
	@java -agentpath:$(CURDIR)/libheap_dumper_seam_probe.$(LIB_EXT) -cp . Demo > /tmp/heap_dumper_seam_probe_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_seam_probe_out.txt; echo "FAIL: heap-dumper-seam-probe (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/heap_dumper_seam_probe_out.txt \
	  && grep -q "HEAP-DUMPER-SEAM-PROBE calls=1 exists=true" /tmp/heap_dumper_seam_probe_out.txt \
	  && grep -q "\[heap-dumper-seam-probe\] VM_HeapDumper::doit seq=1 phase=before" /tmp/heap_dumper_seam_probe_out.txt \
	  && grep -q "\[heap-dumper-seam-probe\] VM_HeapDumper::doit seq=1 phase=after" /tmp/heap_dumper_seam_probe_out.txt \
	  && cat /tmp/heap_dumper_seam_probe_out.txt \
	  && echo "PASS: heap-dumper-seam-probe" \
	  || { cat /tmp/heap_dumper_seam_probe_out.txt; echo "FAIL: heap-dumper-seam-probe"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/heap_dumper_seam_probe_out.txt /tmp/heap-dumper-seam-probe*.hprof