include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,structured-jvm-log-bridge)

TARGETS = libstructured_jvm_log_bridge.$(LIB_EXT)

all: $(TARGETS) Demo.class

libstructured_jvm_log_bridge.$(LIB_EXT): structured_jvm_log_bridge.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libstructured_jvm_log_bridge.$(LIB_EXT) Demo.class
	@echo "=== structured-jvm-log-bridge: defaultStream::write bridge ==="
	java -agentpath:$(CURDIR)/libstructured_jvm_log_bridge.$(LIB_EXT) \
	     -Xlog:gc=info:stderr \
	     -XX:+PrintCompilation \
	     -cp . Demo 2>&1

check: libstructured_jvm_log_bridge.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libstructured_jvm_log_bridge.$(LIB_EXT) \
	      -Xlog:gc=info:stderr \
	      -XX:+PrintCompilation \
	      -cp . Demo > $(HP_TMP).out 2>&1 \
	  || { cat $(HP_TMP).out; echo "FAIL: structured-jvm-log-bridge (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "STRUCTURED-JVM-LOG-BRIDGE" $(HP_TMP).out \
	  && echo "PASS: structured-jvm-log-bridge" \
	  || { cat $(HP_TMP).out; echo "FAIL: structured-jvm-log-bridge"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class /tmp/sjlb_out.txt /tmp/hp-structured-jvm-log-bridge.*
