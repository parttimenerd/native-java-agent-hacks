include ../../common.mk

BUILD_DIR = build
# Per-invocation scratch file for the smoke test (parallel runs must not share it).
HP_TMP := $(call HP_TMP_ROOT,instruction-hooks)

.PHONY: all test check serve clean

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libinstruction_hooks.$(LIB_EXT)
# Three translation units: the hot-patch/discovery engine, the HTTP panel, and
# the JVMTI/JNI agent glue that wires them together.
SRCS   = instr_core.cpp instr_server.cpp instruction_hooks.cpp
HDRS   = instr_core.h instr_server.h $(HOTPATCH_H)

all: $(TARGET) $(BUILD_DIR)/InstructionHooks.class

$(TARGET): $(SRCS) $(HDRS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS)
	@echo "Built: $@"

$(BUILD_DIR)/InstructionHooks.class: InstructionHooks.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) InstructionHooks.java

# -Xint forces interpreter-only execution so the bytecode dispatch is always
# used and the hook reliably fires.  The workload runs once: output goes to a
# scratch file, the JVM exit status is checked first, then the output is
# asserted.  PASS where hook codegen exists (x86_64, aarch64); SKIP elsewhere
# (discovery still verified) — both are acceptable, a crash/FAIL is not.
test: $(TARGET) $(BUILD_DIR)/InstructionHooks.class
	@echo "=== instruction-hooks smoke test ==="
	@out="$(HP_TMP).out"; \
	  java -Xint -agentpath:$(CURDIR)/$(TARGET)=quiet -cp $(BUILD_DIR) InstructionHooks iadd > "$$out" 2>&1; \
	  rc=$$?; \
	  grep -E "hook installed|fired during run|PASS|SKIP|FAIL" "$$out" | head -20; \
	  if [ $$rc -ne 0 ]; then echo "JVM exited with status $$rc"; cat "$$out"; rm -f "$$out"; exit 1; fi; \
	  if ! grep -qE "\[3\] (PASS|SKIP)" "$$out"; then echo "no PASS/SKIP verdict"; cat "$$out"; rm -f "$$out"; exit 1; fi; \
	  rm -f "$$out"

check: test
	@echo "PASS: instruction-hooks"

# Live control panel: opens http://127.0.0.1:7655/ and runs an interpreted
# workload so you can add/remove print hooks in the browser.
serve: $(TARGET) $(BUILD_DIR)/InstructionHooks.class
	java -Xint -agentpath:$(CURDIR)/$(TARGET)=port=7655 -cp $(BUILD_DIR) InstructionHooks serve

# The second rm removes legacy in-tree outputs from before the build/ layout.
clean:
	rm -rf $(BUILD_DIR)
	rm -f libinstruction_hooks.dylib libinstruction_hooks.so InstructionHooks.class test.out
