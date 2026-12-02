include ../../common.mk

TARGETS = liballocation_tracker.$(LIB_EXT)
all: $(TARGETS) Demo.class

liballocation_tracker.$(LIB_EXT): allocation_tracker.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: liballocation_tracker.$(LIB_EXT) Demo.class
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/liballocation_tracker.$(LIB_EXT) -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -qE 'patched G1CollectedHeap::mem_allocate'; \
	printf '%s\n' "$$output" | grep -q 'successfully patched G1CollectedHeap::allocate_new_tlab()'; \
	printf '%s\n' "$$output" | grep -qE 'slow-path \(mem_allocate\) allocations: [1-9][0-9]*'; \
	printf '%s\n' "$$output" | grep -qE 'TLAB refills \(allocate_new_tlab\): +[1-9][0-9]*'; \
	printf '%s\n' "$$output" | grep -qE 'total allocations: [1-9][0-9]*'; \
	printf '%s\n' "$$output" | grep -q '(VMDeath)'; \
	printf '%s\n' "$$output" | grep -q 'PASS: allocation-tracker demo completed'

check: test
	@echo "PASS: allocation-tracker"

clean:
	rm -f $(TARGETS) Demo.class
