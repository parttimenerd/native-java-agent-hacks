include ../common.mk

TARGETS = libcapacity_monitor.dylib
all: $(TARGETS) Demo.class

libcapacity_monitor.dylib: capacity_monitor.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: libcapacity_monitor.dylib Demo.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libcapacity_monitor.dylib -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'capacity_monitor: patched G1CollectedHeap::capacity()'; \
	printf '%s\n' "$$output" | grep -Eq 'cleanup complete \([1-9][0-9]* capacity queries'; \
	printf '%s\n' "$$output" | grep -Eq 'last capacity=[1-9][0-9]*'

check: test
	@echo "PASS: capacity-monitor"

clean:
	rm -f $(TARGETS) Demo.class
