include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,system-gc-interceptor)

TARGETS = libsystem_gc_interceptor.$(LIB_EXT)

all: $(TARGETS) Demo.class

libsystem_gc_interceptor.$(LIB_EXT): system_gc_interceptor.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libsystem_gc_interceptor.$(LIB_EXT) Demo.class
	@echo "=== system-gc-interceptor: Method* entry patch on System.gc / Runtime.gc ==="
	java -Xint -agentpath:$(CURDIR)/libsystem_gc_interceptor.$(LIB_EXT) -cp . Demo 2>&1

check: libsystem_gc_interceptor.$(LIB_EXT) Demo.class
	@java -Xint -agentpath:$(CURDIR)/libsystem_gc_interceptor.$(LIB_EXT) -cp . Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: system-gc-interceptor (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" $(HP_TMP).out \
	  && echo "PASS: system-gc-interceptor" \
	  || { cat $(HP_TMP).out; echo "FAIL: system-gc-interceptor"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class /tmp/sgi_out.txt /tmp/hp-system-gc-interceptor.*
