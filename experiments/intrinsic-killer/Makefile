include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,intrinsic-killer)

TARGETS = $(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT)

all: $(TARGETS) $(BUILD_DIR)/Demo.class

$(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT): intrinsic_killer.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT) $(BUILD_DIR)/Demo.class
	@echo "=== intrinsic-killer: C2Compiler::is_intrinsic_supported vtable patch ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT) -XX:CompileThreshold=2000 -cp $(BUILD_DIR) Demo 2>&1

check: $(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT) $(BUILD_DIR)/Demo.class
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libintrinsic_killer.$(LIB_EXT) -XX:CompileThreshold=2000 -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: intrinsic-killer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "denied intrinsic" $(HP_TMP).out \
	  && rm -f $(HP_TMP).out && echo "PASS: intrinsic-killer" \
	  || { cat $(HP_TMP).out; echo "FAIL: intrinsic-killer"; exit 1; }

# perf contrast: same sqrt loop without the agent (hardware fsqrt intrinsic active)
baseline: $(BUILD_DIR)/Baseline.class
	java -XX:CompileThreshold=2000 -cp $(BUILD_DIR) Baseline

$(BUILD_DIR)/Baseline.class: Baseline.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Baseline.java

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-intrinsic-killer.*
