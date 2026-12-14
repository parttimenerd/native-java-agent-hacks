include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,method-call-counter)

TARGETS = $(BUILD_DIR)/libmethod_call_counter.$(LIB_EXT)

AGENT = -agentpath:$(CURDIR)/$(BUILD_DIR)/libmethod_call_counter.$(LIB_EXT)=method=Demo.work1,method=Demo.work2

all: $(TARGETS) $(BUILD_DIR)/Demo.class

$(BUILD_DIR)/libmethod_call_counter.$(LIB_EXT): method_call_counter.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGETS) $(BUILD_DIR)/Demo.class
	@echo "=== method-call-counter: _i2i_entry counting-forwarder stubs ==="
	java $(AGENT) -cp $(BUILD_DIR) Demo 2>&1

check: $(TARGETS) $(BUILD_DIR)/Demo.class
	@java $(AGENT) -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: method-call-counter (demo exit)"; exit 1; }; \
	grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" $(HP_TMP).out \
	  && grep -q "reverted 2 Method\* patch(es)" $(HP_TMP).out \
	  && { rm -f $(HP_TMP).out; echo "PASS: method-call-counter"; } \
	  || { cat $(HP_TMP).out; rm -f $(HP_TMP).out; echo "FAIL: method-call-counter"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-method-call-counter.*
