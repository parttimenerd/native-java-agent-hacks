include ../../common.mk

TARGET = libjit_cost.$(LIB_EXT)

all: $(TARGET) JitCostDemo.class

$(TARGET): jit_cost.cpp slots.h $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ jit_cost.cpp
	@echo "Built: $@"

JitCostDemo.class: JitCostDemo.java
	javac $(JAVAC_FLAGS) JitCostDemo.java

test: $(TARGET) JitCostDemo.class
	@echo "=== jit-cost smoke test ==="
	java -XX:+TieredCompilation -XX:CompileThreshold=200 \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . JitCostDemo 2>&1

check: $(TARGET) JitCostDemo.class
	@set -o pipefail; out=$$(java -XX:+TieredCompilation -XX:CompileThreshold=200 \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . JitCostDemo 2>&1); rc=$$?; \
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
	rm -f $(TARGET) JitCostDemo.class
