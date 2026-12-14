include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,exception-suppressor)

TARGETS = $(BUILD_DIR)/libexception_suppressor.$(LIB_EXT) $(BUILD_DIR)/libinjector.$(LIB_EXT)

all: $(TARGETS) $(BUILD_DIR)/Demo.class

$(BUILD_DIR)/libexception_suppressor.$(LIB_EXT): exception_suppressor.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/libinjector.$(LIB_EXT): injector.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGETS) $(BUILD_DIR)/Demo.class
	@echo "=== exception-suppressor: AsyncExceptionHandshake::do_thread vtable patch ==="
	@java \
	  -agentpath:$(CURDIR)/$(BUILD_DIR)/libexception_suppressor.$(LIB_EXT) \
	  -agentpath:$(CURDIR)/$(BUILD_DIR)/libinjector.$(LIB_EXT) \
	  -cp $(BUILD_DIR) Demo 2>&1 | tee $(HP_TMP).out
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "5 exception(s) suppressed; patch reverted" $(HP_TMP).out \
	  || { rm -f $(HP_TMP).out; echo "FAIL: exception-suppressor"; exit 1; }
	@rm -f $(HP_TMP).out

check: test
	@echo "PASS: exception-suppressor"

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-exception-suppressor.*
