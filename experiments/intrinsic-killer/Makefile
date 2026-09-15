include ../../common.mk

TARGETS = libintrinsic_killer.dylib

all: $(TARGETS) Demo.class

libintrinsic_killer.dylib: intrinsic_killer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libintrinsic_killer.dylib Demo.class
	@echo "=== intrinsic-killer: C2Compiler::is_intrinsic_supported vtable patch ==="
	java -agentpath:$(CURDIR)/libintrinsic_killer.dylib -XX:CompileThreshold=2000 -cp . Demo 2>&1

check: libintrinsic_killer.dylib Demo.class
	@java -agentpath:$(CURDIR)/libintrinsic_killer.dylib -XX:CompileThreshold=2000 -cp . Demo 2>&1 \
	  | tee /tmp/intrinsic_killer_out.txt | grep -q "DEMO-PASS" \
	  && grep -q "denied intrinsic" /tmp/intrinsic_killer_out.txt \
	  && echo "PASS: intrinsic-killer" \
	  || { echo "FAIL: intrinsic-killer"; exit 1; }

# perf contrast: same sqrt loop without the agent (hardware fsqrt intrinsic active)
baseline: Baseline.class
	java -XX:CompileThreshold=2000 -cp . Baseline

Baseline.class: Baseline.java
	javac Baseline.java

clean:
	rm -f $(TARGETS) Demo*.class Baseline*.class