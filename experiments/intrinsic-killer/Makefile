include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,intrinsic-killer)

TARGETS = libintrinsic_killer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libintrinsic_killer.$(LIB_EXT): intrinsic_killer.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libintrinsic_killer.$(LIB_EXT) Demo.class
	@echo "=== intrinsic-killer: C2Compiler::is_intrinsic_supported vtable patch ==="
	java -agentpath:$(CURDIR)/libintrinsic_killer.$(LIB_EXT) -XX:CompileThreshold=2000 -cp . Demo 2>&1

check: libintrinsic_killer.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libintrinsic_killer.$(LIB_EXT) -XX:CompileThreshold=2000 -cp . Demo 2>&1 \
	  | tee $(HP_TMP).out | grep -q "DEMO-PASS" \
	  && grep -q "denied intrinsic" $(HP_TMP).out \
	  && echo "PASS: intrinsic-killer" \
	  || { echo "FAIL: intrinsic-killer"; exit 1; }

# perf contrast: same sqrt loop without the agent (hardware fsqrt intrinsic active)
baseline: Baseline.class
	java -XX:CompileThreshold=2000 -cp . Baseline

Baseline.class: Baseline.java
	javac $(JAVAC_FLAGS) Baseline.java

clean:
	rm -f $(TARGETS) Demo*.class Baseline*.class /tmp/intrinsic_killer_out.txt /tmp/hp-intrinsic-killer.*
