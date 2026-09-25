include ../../common.mk

TARGETS = libthread_dump_spy.$(LIB_EXT)

all: $(TARGETS) Demo.class

libthread_dump_spy.$(LIB_EXT): thread_dump_spy.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libthread_dump_spy.$(LIB_EXT) Demo.class
	@echo "=== thread-dump-spy: VM_ThreadDump::doit vtable patch ==="
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libthread_dump_spy.$(LIB_EXT) -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -q 'VM_ThreadDump::doit patched at slot 0'; \
	printf '%s\n' "$$output" | grep -Eq 'VM_ThreadDump::doit\(\) #[0-9]+'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: thread-dump-spy"

clean:
	rm -f $(TARGETS) Demo.class
