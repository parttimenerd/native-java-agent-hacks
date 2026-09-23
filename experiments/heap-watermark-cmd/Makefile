include ../../common.mk

TARGETS = libheap_watermark_cmd.$(LIB_EXT)

all: $(TARGETS) Demo.class

libheap_watermark_cmd.$(LIB_EXT): heap_watermark_cmd.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

# Fires at 40% to make the demo reliably trigger without needing huge heap
test: libheap_watermark_cmd.$(LIB_EXT) Demo.class
	@echo "=== heap-watermark-cmd: VM_GC_Operation::doit_epilogue vtable patch ==="
	@set -o pipefail; output=$$(java '-agentpath:$(CURDIR)/libheap_watermark_cmd.$(LIB_EXT)=watermark=40,verbose,cooldown=5,cmd=echo ALERT: heap at %u%% used pid=%p' \
	     -XX:+UseG1GC -Xmx64m \
	     -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -Eq 'patched [0-9]+ vtables'; \
	printf '%s\n' "$$output" | grep -q 'FIRING #1'; \
	printf '%s\n' "$$output" | grep -Eq 'ALERT: heap at [0-9]+% used'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

# Show the fullgc=1 path
test-fullgc: libheap_watermark_cmd.$(LIB_EXT) Demo.class
	@echo "=== heap-watermark-cmd: fullgc=1 path ==="
	@set -o pipefail; output=$$(java '-agentpath:$(CURDIR)/libheap_watermark_cmd.$(LIB_EXT)=watermark=1,fullgc=1,cooldown=5,verbose,cmd=echo ALERT: still high after full GC: %u%%' \
	     -XX:+UseG1GC -Xmx64m \
	     -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -q 'after full GC:'; \
	printf '%s\n' "$$output" | grep -q 'FIRING #1'; \
	printf '%s\n' "$$output" | grep -q 'ALERT: still high'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: heap-watermark-cmd"

clean:
	rm -f $(TARGETS) Demo.class
