include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libjfr_throttle_override.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): jfr_throttle_override.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

# The demo itself asserts (DEMO-PASS) that far more than the 100/s throttle
# budget of jdk.ObjectAllocationSample events survive with the agent loaded.
test: $(TARGET) $(DEMO_CLASS)
	@echo "=== jfr-throttle-override: JfrEventThrottler::next_window_params vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'JfrEventThrottler::next_window_params'; \
	printf '%s\n' "$$output" | grep -q 'DEMO-PASS'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]+ window boundaries intercepted; patch reverted'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

# Same recording without the agent: shows the throttle budget being enforced.
baseline: $(DEMO_CLASS)
	java -cp $(BUILD_DIR) Demo --no-assert

check: test
	@echo "PASS: jfr-throttle-override"

clean:
	rm -rf $(BUILD_DIR)
	rm -f *.jfr

.PHONY: all test baseline check clean
