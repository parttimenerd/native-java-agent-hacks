include ../../common.mk

TARGETS = libdcmd_policy.$(LIB_EXT) Demo.class

OPTS_MAIN = system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit
OPTS_JFR = thread_dump=refuse,jfr_start=rate-limit:60000

all: $(TARGETS)

libdcmd_policy.$(LIB_EXT): dcmd_policy.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: $(TARGETS)
	@echo "=== dcmd-policy scenario main: $(OPTS_MAIN) ==="
	java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp . Demo main 2>&1
	@echo "=== dcmd-policy scenario jfr: $(OPTS_JFR) ==="
	java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp . Demo jfr 2>&1

check: $(TARGETS)
	@java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp . Demo main > /tmp/dcmd_policy_main.txt 2>&1 \
	  && java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp . Demo jfr > /tmp/dcmd_policy_jfr.txt 2>&1 \
	  || { cat /tmp/dcmd_policy_main.txt /tmp/dcmd_policy_jfr.txt; echo "FAIL: dcmd-policy (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/dcmd_policy_main.txt \
	  && grep -q "system_gc=2/1" /tmp/dcmd_policy_main.txt \
	  && grep -q "DEMO-PASS" /tmp/dcmd_policy_jfr.txt \
	  && grep -q "jfr_start=1/1" /tmp/dcmd_policy_jfr.txt \
	  && echo "PASS: dcmd-policy" \
	  || { cat /tmp/dcmd_policy_main.txt /tmp/dcmd_policy_jfr.txt; echo "FAIL: dcmd-policy"; exit 1; }

clean:
	rm -f libdcmd_policy.$(LIB_EXT) Demo*.class
