include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,structured-jvm-log-bridge)

TARGETS = $(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT)

all: $(TARGETS) $(BUILD_DIR)/Demo.class

$(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT): structured_jvm_log_bridge.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT) $(BUILD_DIR)/Demo.class
	@echo "=== structured-jvm-log-bridge: defaultStream::write bridge ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT) \
	     -Xlog:gc=info:stderr \
	     -XX:+PrintCompilation \
	     -cp $(BUILD_DIR) Demo 2>&1

check: $(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT) $(BUILD_DIR)/Demo.class
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libstructured_jvm_log_bridge.$(LIB_EXT) \
	      -Xlog:gc=info:stderr \
	      -XX:+PrintCompilation \
	      -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: structured-jvm-log-bridge (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "STRUCTURED-JVM-LOG-BRIDGE" $(HP_TMP).out \
	  && rm -f $(HP_TMP).out && echo "PASS: structured-jvm-log-bridge" \
	  || { cat $(HP_TMP).out; echo "FAIL: structured-jvm-log-bridge"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-structured-jvm-log-bridge.*
