include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libjit_logger.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): jit_logger.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== jit-logger: C2Compiler::compile_method vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(BUILD_DIR)/libjit_logger.$(LIB_EXT) \
	     -XX:+TieredCompilation -XX:CompileThreshold=100 \
	     -cp $(BUILD_DIR) Demo 2>&1); \
	printf '%s\n' "$$output" | head -60; \
	printf '%s\n' "$$output" | grep -Eq 'compile_method patched at slot [0-9]+'; \
	printf '%s\n' "$$output" | grep -Eq '#[0-9]+ +bci=[0-9]+'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]*[1-9][0-9]* compilations observed; patch reverted'

check: test
	@echo "PASS: jit-logger"

clean:
	rm -rf $(BUILD_DIR)
