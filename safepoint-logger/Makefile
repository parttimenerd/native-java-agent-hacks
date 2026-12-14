# safepoint-logger — log every VM operation with name, duration and thread.
#   make        build/libsafepoint_logger.{so,dylib} + SafepointLoggerDemo
#   make demo   run the demo and show the output
#   make check  run the demo with assertions → "PASS: safepoint-logger"
# Behavioural tests: tests/agents/test_safepoint_logger.py

include ../common.mk

BUILD_DIR = build
TARGET    = $(BUILD_DIR)/libsafepoint_logger.$(LIB_EXT)
DEMO      = $(BUILD_DIR)/SafepointLoggerDemo.class

.PHONY: all demo test check clean

all: $(TARGET) $(DEMO)

$(BUILD_DIR):
	mkdir -p $@

$(TARGET): safepoint_logger.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

$(DEMO): SafepointLoggerDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) $<

demo: $(TARGET) $(DEMO)
	java -Xmx128m -Xms32m -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) SafepointLoggerDemo

# make test shows the full output (tests/agents/test_revert.py reads the
# VMDeath revert marker from it), then asserts.
test: demo check

# Named per-op lines, the exit summary and the VMDeath revert must all appear.
check: $(TARGET) $(DEMO)
	@set -o pipefail; set -e; output=$$(java -Xmx128m -Xms32m \
	     -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) SafepointLoggerDemo 2>&1); \
	n=$$(printf '%s\n' "$$output" | grep -c '^\[safepoint\]'); \
	printf '%s\n' "$$output" | grep -q 'SafepointLoggerDemo done' \
	  && printf '%s\n' "$$output" | grep -q 'patches reverted' \
	  && printf '%s\n' "$$output" | grep -qE '\[safepoint\] (G1Collect|SystemGC|ThreadDump|HeapDumper|TryInitiate|G1Pause)' \
	  && printf '%s\n' "$$output" | grep -q '^\[safepoint-summary\] per-op wall-clock pauses' \
	  && printf '%s\n' "$$output" | grep -qE '^\[safepoint-summary\] \S+ +count=[0-9]+ total=[0-9.]+ms max=[0-9.]+ms' \
	  && [ "$$n" -ge 3 ] \
	  && echo "PASS: safepoint-logger ($$n safepoint lines)" \
	  || { printf '%s\n' "$$output"; echo "FAIL: safepoint-logger ($$n safepoint lines)"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
