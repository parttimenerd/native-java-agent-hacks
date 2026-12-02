include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,dcmd-policy)

TARGETS = libdcmd_policy.$(LIB_EXT) Demo.class

OPTS_MAIN = system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit
OPTS_JFR = thread_dump=refuse,jfr_start=rate-limit:60000

all: $(TARGETS)

libdcmd_policy.$(LIB_EXT): dcmd_policy.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: $(TARGETS)
	@echo "=== dcmd-policy scenario main: $(OPTS_MAIN) ==="
	java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp . Demo main 2>&1
	@echo "=== dcmd-policy scenario jfr: $(OPTS_JFR) ==="
	java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp . Demo jfr 2>&1

check: $(TARGETS)
	@java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp . Demo main > $(HP_TMP).main.out 2>&1 \
	  && java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp . Demo jfr > $(HP_TMP).jfr.out 2>&1 \
	  || { cat $(HP_TMP).main.out $(HP_TMP).jfr.out; echo "FAIL: dcmd-policy (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).main.out \
	  && grep -q "system_gc=2/1" $(HP_TMP).main.out \
	  && grep -q "DEMO-PASS" $(HP_TMP).jfr.out \
	  && grep -q "jfr_start=1/1" $(HP_TMP).jfr.out \
	  && echo "PASS: dcmd-policy" \
	  || { cat $(HP_TMP).main.out $(HP_TMP).jfr.out; echo "FAIL: dcmd-policy"; exit 1; }

clean:
	rm -f libdcmd_policy.$(LIB_EXT) Demo*.class /tmp/dcmd_policy_main.txt /tmp/dcmd_policy_jfr.txt /tmp/dcmd-policy-demo.hprof /tmp/dcmd-policy-demo-threads.txt /tmp/dcmd-policy-demo.jfr /tmp/dcmd-policy-demo-rec.jfr /tmp/dcmd-policy-demo-rec2.jfr /tmp/hp-dcmd-policy.*
	rm -f hotspot-pid-*.jfr
