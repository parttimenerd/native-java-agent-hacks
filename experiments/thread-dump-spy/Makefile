include ../../common.mk

TARGETS = libthread_dump_spy.$(LIB_EXT)

all: $(TARGETS) Demo.class

libthread_dump_spy.$(LIB_EXT): thread_dump_spy.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libthread_dump_spy.$(LIB_EXT) Demo.class
	@echo "=== thread-dump-spy: concrete-op doit vtable patches ==="
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libthread_dump_spy.$(LIB_EXT) -cp . Demo 2>&1); \
	rca() { printf '%s\n' "$$output" | grep -Eq "$$1" || { echo "MISS: $$1"; exit 1; }; }; \
	printf '%s\n' "$$output" | head -60; \
	rca 'patched doit\(\) on 3 concrete op classes'; \
	rca 'VM_ThreadDump::doit\(\) #[0-9]+'; \
	rca 'VM_PrintThreads::doit\(\) #[0-9]+'; \
	rca 'VM_FindDeadlocks::doit\(\) #[0-9]+'; \
	rca 'Demo done.'

check: test
	@echo "PASS: thread-dump-spy"

clean:
	rm -f $(TARGETS) Demo.class
