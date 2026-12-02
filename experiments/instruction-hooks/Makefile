include ../../common.mk

TARGET = libinstruction_hooks.$(LIB_EXT)
# Three translation units: the hot-patch/discovery engine, the HTTP panel, and
# the JVMTI/JNI agent glue that wires them together.
SRCS   = instr_core.cpp instr_server.cpp instruction_hooks.cpp
HDRS   = instr_core.h instr_server.h ../../hotpatch/hotpatch.h

all: $(TARGET) InstructionHooks.class

$(TARGET): $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS)
	@echo "Built: $@"

InstructionHooks.class: InstructionHooks.java
	javac InstructionHooks.java

# -Xint forces interpreter-only execution so the bytecode dispatch is always
# used and the hook reliably fires.  The workload runs once: output goes to a
# file, the JVM exit status is checked first, then the output is asserted.
# PASS on x86_64 (hook fires); SKIP on arches where the hook wrapper is gated
# (discovery still verified) — both are acceptable, a crash/FAIL is not.
test: $(TARGET) InstructionHooks.class
	@echo "=== instruction-hooks smoke test ==="
	@java -Xint -agentpath:$(CURDIR)/$(TARGET)=quiet -cp . InstructionHooks iadd > test.out 2>&1; \
	  rc=$$?; \
	  grep -E "hook installed|fired during run|PASS|SKIP|FAIL" test.out | head -20; \
	  if [ $$rc -ne 0 ]; then echo "JVM exited with status $$rc"; cat test.out; exit 1; fi; \
	  grep -qE "\[3\] (PASS|SKIP)" test.out || { echo "no PASS/SKIP verdict"; exit 1; }

check: test
	@echo "PASS: instruction-hooks"

# Live control panel: opens http://127.0.0.1:7655/ and runs an interpreted
# workload so you can add/remove print hooks in the browser.
serve: $(TARGET) InstructionHooks.class
	java -Xint -agentpath:$(CURDIR)/$(TARGET)=port=7655 -cp . InstructionHooks serve

clean:
	rm -f libinstruction_hooks.dylib libinstruction_hooks.so InstructionHooks.class test.out
