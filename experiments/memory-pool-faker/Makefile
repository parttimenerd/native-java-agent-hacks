include ../../common.mk

TARGETS = libmemory_pool_faker.$(LIB_EXT)

all: $(TARGETS) Demo.class

libmemory_pool_faker.$(LIB_EXT): memory_pool_faker.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libmemory_pool_faker.$(LIB_EXT) Demo.class
	@echo "=== memory-pool-faker: G1EdenPool::get_memory_usage vtable patch ==="
	java -agentpath:$(CURDIR)/libmemory_pool_faker.$(LIB_EXT) \
	     -XX:+UseG1GC \
	     -cp . Demo 2>&1

check: test
	@echo "PASS: memory-pool-faker"

clean:
	rm -f $(TARGETS) Demo.class
