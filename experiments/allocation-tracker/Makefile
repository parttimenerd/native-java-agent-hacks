include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/liballocation_tracker.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): allocation_tracker.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGET) $(DEMO_CLASS)
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(BUILD_DIR)/liballocation_tracker.$(LIB_EXT) -cp $(BUILD_DIR) Demo 2>&1); \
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
	rm -rf $(BUILD_DIR)
	rm -f Demo.class liballocation_tracker.dylib liballocation_tracker.so
