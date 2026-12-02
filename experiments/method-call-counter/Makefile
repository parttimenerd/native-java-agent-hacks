include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,method-call-counter)

TARGETS = libmethod_call_counter.$(LIB_EXT)

AGENT = -agentpath:$(CURDIR)/libmethod_call_counter.$(LIB_EXT)=method=Demo.work1,method=Demo.work2

all: $(TARGETS) Demo.class

libmethod_call_counter.$(LIB_EXT): method_call_counter.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: $(TARGETS) Demo.class
	@echo "=== method-call-counter: _i2i_entry counting-forwarder stubs ==="
	java $(AGENT) -cp . Demo 2>&1

check: $(TARGETS) Demo.class
	@java $(AGENT) -cp . Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	if grep -q "SKIP-ARCH" $(HP_TMP).out; then \
	  echo "PASS: method-call-counter (skipped: unsupported arch)"; exit 0; fi; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: method-call-counter (demo exit)"; exit 1; }; \
	grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" $(HP_TMP).out \
	  && echo "PASS: method-call-counter" \
	  || { cat $(HP_TMP).out; echo "FAIL: method-call-counter"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class /tmp/mcc_out.txt /tmp/hp-method-call-counter.*
