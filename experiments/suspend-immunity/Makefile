include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,suspend-immunity)

TARGETS = libsuspend_immunity.$(LIB_EXT)

all: $(TARGETS) Demo.class

libsuspend_immunity.$(LIB_EXT): suspend_immunity.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libsuspend_immunity.$(LIB_EXT) Demo.class
	@echo "=== suspend-immunity: SuspendThreadHandshake::do_thread vtable patch ==="
	java -agentpath:$(CURDIR)/libsuspend_immunity.$(LIB_EXT) -cp . Demo 2>&1

check: libsuspend_immunity.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libsuspend_immunity.$(LIB_EXT) -cp . Demo 2>&1 \
	  | tee $(HP_TMP).out | grep -q "DEMO-PASS" \
	  && grep -q "dropped SuspendThreadHandshake" $(HP_TMP).out \
	  && echo "PASS: suspend-immunity" \
	  || { echo "FAIL: suspend-immunity"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class /tmp/suspend_immunity_out.txt /tmp/hp-suspend-immunity.*
