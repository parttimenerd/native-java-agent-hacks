include ../../common.mk

TARGETS = libheap_dumper_sanitizer.dylib

all: $(TARGETS) Demo.class

libheap_dumper_sanitizer.dylib: heap_dumper_sanitizer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libheap_dumper_sanitizer.dylib Demo.class
	@rm -f /tmp/heap_dumper_sanitizer_out.txt
	@java -agentpath:$(CURDIR)/libheap_dumper_sanitizer.dylib -cp . Demo > /tmp/heap_dumper_sanitizer_out.txt 2>&1 \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -Eq "HEAP-DUMPER-SANITIZER calls=[1-9][0-9]* primitiveCalls=[1-9][0-9]* objectCalls=[0-9]+ zeroedCalls=[1-9][0-9]* primArrayCalls=[1-9][0-9]* objectArrayCalls=[1-9][0-9]* lastTag=[1-9][0-9]* requestedExists=true requestedSize=[1-9][0-9]* replyLooksReal=true tokenPresent=false pinPresent=false codePresent=false markerPresent=false ownerPresent=true arraySecretPresent=true aliasPresent=true" /tmp/heap_dumper_sanitizer_out.txt \
	  && grep -q "patched DumperSupport::dump_field_value with zeroing sanitizer" /tmp/heap_dumper_sanitizer_out.txt \
	  && cat /tmp/heap_dumper_sanitizer_out.txt \
	  && echo "PASS: heap-dumper-sanitizer" \
	  || { cat /tmp/heap_dumper_sanitizer_out.txt; echo "FAIL: heap-dumper-sanitizer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/heap_dumper_sanitizer_out.txt /tmp/heap-dumper-sanitizer-requested-*.hprof /tmp/sanitized_heap_vmop.hprof