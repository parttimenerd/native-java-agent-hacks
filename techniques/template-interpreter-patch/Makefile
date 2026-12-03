include ../../common.mk

HP_TMP := $(call HP_TMP_ROOT,template-interpreter-patch)

TARGETS = libtemplate_interpreter_patch.$(LIB_EXT)

all: $(TARGETS) Demo.class

libtemplate_interpreter_patch.$(LIB_EXT): template_interpreter_patch.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: $(TARGETS) Demo.class
	@echo "=== template-interpreter-patch: dispatch table patch demo ==="
	java -Xint -agentpath:$(CURDIR)/libtemplate_interpreter_patch.$(LIB_EXT) -cp . Demo 2>&1

# Requires -Xint: the patch intercepts the template interpreter; JIT-compiled code
# bypasses bytecode dispatch and would not fire the hook.
check: $(TARGETS) Demo.class
	@java -Xint -agentpath:$(CURDIR)/libtemplate_interpreter_patch.$(LIB_EXT) -cp . Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: template-interpreter-patch (demo exit)"; exit 1; }; \
	grep -q "hook fired.*PASS" $(HP_TMP).out || { cat $(HP_TMP).out; echo "FAIL: template-interpreter-patch (hook never fired)"; exit 1; }; \
	echo "PASS: template-interpreter-patch"

clean:
	rm -f $(TARGETS) Demo.class /tmp/hp-template-interpreter-patch.*
