include ../common.mk

TARGETS = liballocation_tracker.dylib
all: $(TARGETS) Demo.class

liballocation_tracker.dylib: allocation_tracker.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: liballocation_tracker.dylib Demo.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/liballocation_tracker.dylib -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'successfully patched G1CollectedHeap::mem_allocate()'; \
	printf '%s\n' "$$output" | grep -q 'allocation_tracker statistics:'; \
	printf '%s\n' "$$output" | grep -q 'PASS: allocation-tracker demo completed'

check: test
	@echo "PASS: allocation-tracker"

clean:
	rm -f $(TARGETS) Demo.class
