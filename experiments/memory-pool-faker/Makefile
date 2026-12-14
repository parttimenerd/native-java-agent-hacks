include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libmemory_pool_faker.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): memory_pool_faker.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== memory-pool-faker: G1EdenPool::get_memory_usage vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(BUILD_DIR)/libmemory_pool_faker.$(LIB_EXT) \
	     -XX:+UseG1GC \
	     -cp $(BUILD_DIR) Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -Eq 'get_memory_usage patched at slot [0-9]+'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]*[1-9][0-9]* get_memory_usage calls intercepted'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: memory-pool-faker"

clean:
	rm -rf $(BUILD_DIR)
