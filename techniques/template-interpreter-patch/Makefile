# template-interpreter-patch — JVMTI agent that patches the iconst_0 entry of
# TemplateInterpreter::_normal_table/_active_table with a counting wrapper.
include ../../common.mk

BUILD_DIR  = build
TARGET     = $(BUILD_DIR)/libtemplate_interpreter_patch.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class
HP_TMP    := $(call HP_TMP_ROOT,template-interpreter-patch)

.PHONY: all test check clean

all: $(TARGET) $(DEMO_CLASS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): template_interpreter_patch.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

# Requires -Xint: the patch intercepts the template interpreter; JIT-compiled
# code bypasses bytecode dispatch and would not fire the hook.
test: $(TARGET) $(DEMO_CLASS)
	@echo "=== template-interpreter-patch: dispatch table patch demo ==="
	java -Xint -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo 2>&1

# Asserts: clean exit, Demo's result unchanged by the wrappers, hook fired,
# tables reverted on VMDeath.
check: $(TARGET) $(DEMO_CLASS)
	@java -Xint -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: template-interpreter-patch (demo exit $$RC)"; exit 1; }; \
	grep -q "sum(0..999) = 499500" $(HP_TMP).out \
	  && grep -q "hook fired [1-9][0-9]* time(s): PASS" $(HP_TMP).out \
	  && grep -q "reverted iconst_0 in" $(HP_TMP).out \
	  || { cat $(HP_TMP).out; echo "FAIL: template-interpreter-patch"; exit 1; }; \
	rm -f $(HP_TMP).out; echo "PASS: template-interpreter-patch"

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-template-interpreter-patch.*
