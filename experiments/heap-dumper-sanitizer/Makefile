include ../../common.mk

TARGETS = libheap_dumper_sanitizer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_dumper_sanitizer.$(LIB_EXT): heap_dumper_sanitizer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dumper_sanitizer.$(LIB_EXT) Demo.class
	@rm -f /tmp/heap_dumper_sanitizer_out.txt
	@java -agentpath:$(CURDIR)/libheap_dumper_sanitizer.$(LIB_EXT) -cp . Demo > /tmp/heap_dumper_sanitizer_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "GZ-DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* replyLooksReal=true tokenPresent=(true|false) pinPresent=(true|false) arraySecretPresent=false ownerPresent=true aliasPresent=true markerPresent=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "GZ-HEAP-DUMPER-SANITIZER zeroedArrays=[1-9][0-9]* zeroedBytes=[1-9][0-9]* gzExists=true decompressedSize=[1-9][0-9]* replyLooksReal=true gzArraySecretPresent=false gzOwnerPresent=true gzAliasPresent=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "patched VM_HeapDumper::doit" /tmp/heap_dumper_sanitizer_out.txt \
	  && cat /tmp/heap_dumper_sanitizer_out.txt \
	  && echo "PASS: heap-dumper-sanitizer" \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/heap_dumper_sanitizer_out.txt /tmp/heap-dumper-sanitizer-requested-*.hprof /tmp/heap-dumper-sanitizer-gz-*.hprof.gz /tmp/sanitized_heap_vmop.hprof