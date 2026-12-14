include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libjit_cost.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/JitCostDemo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): jit_cost.cpp slots.h $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ jit_cost.cpp
	@echo "Built: $@"

$(DEMO_CLASS): JitCostDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) JitCostDemo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== jit-cost smoke test ==="
	java -XX:+TieredCompilation -XX:CompileThreshold=200 \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) JitCostDemo 2>&1

check: $(TARGET) $(DEMO_CLASS)
	@set -o pipefail; out=$$(java -XX:+TieredCompilation -XX:CompileThreshold=200 \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) JitCostDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'jit-cost: patched Compiler::compile_method (C1)' \
	  && printf '%s\n' "$$out" | grep -q 'jit-cost: patched C2Compiler::compile_method (C2)' \
	  && printf '%s\n' "$$out" | grep -qE '\[jit-cost\] [0-9]+ compilations, [0-9.]+ ms total' \
	  && printf '%s\n' "$$out" | grep -q '\[jit-cost\] slowest compiles' \
	  && printf '%s\n' "$$out" | grep -qE '[0-9.]+ ms  C[12]  \S+::\S+' \
	  && printf '%s\n' "$$out" | grep -q 'jit-cost: patches reverted' \
	  && printf '%s\n' "$$out" | grep -q 'JitCostDemo done' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: jit-cost" \
	  || { printf '%s\n' "$$out"; echo "FAIL: jit-cost"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
