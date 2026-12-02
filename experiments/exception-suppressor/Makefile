include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,exception-suppressor)

TARGETS = libexception_suppressor.$(LIB_EXT) libinjector.$(LIB_EXT)

all: $(TARGETS) Demo.class

libexception_suppressor.$(LIB_EXT): exception_suppressor.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

libinjector.$(LIB_EXT): injector.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: $(TARGETS) Demo.class
	@echo "=== exception-suppressor: AsyncExceptionHandshake::do_thread vtable patch ==="
	@java \
	  -agentpath:$(CURDIR)/libexception_suppressor.$(LIB_EXT) \
	  -agentpath:$(CURDIR)/libinjector.$(LIB_EXT) \
	  -cp . Demo 2>&1 | tee $(HP_TMP).out
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  || { echo "FAIL: exception-suppressor"; exit 1; }

check: test
	@echo "PASS: exception-suppressor"

clean:
	rm -f $(TARGETS) Demo.class /tmp/exception_suppressor_out.txt /tmp/hp-exception-suppressor.*
