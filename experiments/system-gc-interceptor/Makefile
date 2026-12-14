include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,system-gc-interceptor)

TARGET = $(BUILD_DIR)/libsystem_gc_interceptor.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): system_gc_interceptor.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

# -Xint is required (test and check): JIT-compiled callers bypass the patched
# Method* interpreter entries, so System.gc() would no longer be intercepted.
test: $(TARGET) $(DEMO_CLASS)
	@echo "=== system-gc-interceptor: Method* entry patch on System.gc / Runtime.gc ==="
	java -Xint -agentpath:$(CURDIR)/$(BUILD_DIR)/libsystem_gc_interceptor.$(LIB_EXT) -cp $(BUILD_DIR) Demo 2>&1

check: $(TARGET) $(DEMO_CLASS)
	@java -Xint -agentpath:$(CURDIR)/$(BUILD_DIR)/libsystem_gc_interceptor.$(LIB_EXT) -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: system-gc-interceptor (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" $(HP_TMP).out \
	  && rm -f $(HP_TMP).out && echo "PASS: system-gc-interceptor" \
	  || { cat $(HP_TMP).out; echo "FAIL: system-gc-interceptor"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-system-gc-interceptor.*
