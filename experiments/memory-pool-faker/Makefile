include ../../common.mk

TARGETS = libmemory_pool_faker.$(LIB_EXT)

all: $(TARGETS) Demo.class

libmemory_pool_faker.$(LIB_EXT): memory_pool_faker.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libmemory_pool_faker.$(LIB_EXT) Demo.class
	@echo "=== memory-pool-faker: G1EdenPool::get_memory_usage vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libmemory_pool_faker.$(LIB_EXT) \
	     -XX:+UseG1GC \
	     -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -q 'get_memory_usage patched at slot 4'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]*[1-9][0-9]* get_memory_usage calls intercepted'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: memory-pool-faker"

clean:
	rm -f $(TARGETS) Demo.class
