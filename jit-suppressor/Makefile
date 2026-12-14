# jit-suppressor — keep chosen classes/methods out of the JIT at runtime.
#   make        build/libjit_suppressor.{so,dylib} + JitSuppressor/JitSuppressorDemo classes
#   make check  run the demo with -XX:+PrintCompilation → "PASS: jit-suppressor"
# Behavioural tests: tests/agents/test_jit_suppressor.py

include ../common.mk

BUILD_DIR = build
TARGET    = $(BUILD_DIR)/libjit_suppressor.$(LIB_EXT)
CLASSES   = $(BUILD_DIR)/JitSuppressor.class $(BUILD_DIR)/JitSuppressorDemo.class

.PHONY: all test check clean

all: $(TARGET) $(CLASSES)

$(BUILD_DIR):
	mkdir -p $@

$(TARGET): jit_suppressor.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(BUILD_DIR)/%.class: %.java JitSuppressor.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) $<

test: check

check: $(TARGET) $(CLASSES)
	@set -o pipefail; set -e; output=$$(java -XX:+PrintCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) JitSuppressorDemo 2>&1); \
	printf '%s\n' "$$output" | grep -q 'suppressed: true' \
	  && printf '%s\n' "$$output" | grep -q 're-allowed: true' \
	  && printf '%s\n' "$$output" | grep -q 'JitSuppressorDemo done' \
	  && printf '%s\n' "$$output" | grep -qE 'VM shutting down \([1-9][0-9]* method\(s\) marked not-compilable, [0-9]+ reverted\)' \
	  && echo "PASS: jit-suppressor" \
	  || { printf '%s\n' "$$output"; echo "FAIL: jit-suppressor"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
