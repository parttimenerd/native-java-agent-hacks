include ../../common.mk

TARGETS = libjfr_start_policy_guard.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjfr_start_policy_guard.$(LIB_EXT): jfr_start_policy_guard.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libjfr_start_policy_guard.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libjfr_start_policy_guard.$(LIB_EXT) -cp . Demo > /tmp/jfr_start_policy_guard_out.txt 2>&1 \
	  || { cat /tmp/jfr_start_policy_guard_out.txt; echo "FAIL: jfr-start-policy-guard (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/jfr_start_policy_guard_out.txt \
	  && grep -q "JFR-START-POLICY-GUARD blockedStarts=2" /tmp/jfr_start_policy_guard_out.txt \
	  && grep -q "blocked JFR.start seq=1 source=AttachAPI" /tmp/jfr_start_policy_guard_out.txt \
	  && grep -q "blocked JFR.start seq=2 source=AttachAPI" /tmp/jfr_start_policy_guard_out.txt \
	  && grep -q "blockedFileExists=false" /tmp/jfr_start_policy_guard_out.txt \
	  && cat /tmp/jfr_start_policy_guard_out.txt \
	  && echo "PASS: jfr-start-policy-guard" \
	  || { cat /tmp/jfr_start_policy_guard_out.txt; echo "FAIL: jfr-start-policy-guard"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/jfr_start_policy_guard_out.txt /tmp/jfr-start-policy-guard-blocked.jfr