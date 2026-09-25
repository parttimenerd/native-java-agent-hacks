include ../../common.mk

TARGETS = libdcmd_policy.$(LIB_EXT)

POLICY_OPTS = system_gc=rate-limit:4000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit

all: $(TARGETS) Demo.class

libdcmd_policy.$(LIB_EXT): dcmd_policy.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libdcmd_policy.$(LIB_EXT) Demo.class
	@echo "=== dcmd-policy: $(POLICY_OPTS) ==="
	java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(POLICY_OPTS) -cp . Demo 2>&1

check: libdcmd_policy.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libdcmd_policy.$(LIB_EXT)=$(POLICY_OPTS) -cp . Demo > /tmp/dcmd_policy_out.txt 2>&1 \
	  || { cat /tmp/dcmd_policy_out.txt; echo "FAIL: dcmd-policy (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/dcmd_policy_out.txt \
	  && grep -q "DCMD-POLICY system_gc=1/1 heap_dump=0/1 thread_dump_to_file=1/0 jfr_start=0/1 allowed=2 blocked=3" /tmp/dcmd_policy_out.txt \
	  && echo "PASS: dcmd-policy" \
	  || { cat /tmp/dcmd_policy_out.txt; echo "FAIL: dcmd-policy"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class
