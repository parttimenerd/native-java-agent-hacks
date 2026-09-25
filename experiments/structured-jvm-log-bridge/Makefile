include ../../common.mk

TARGETS = libstructured_jvm_log_bridge.$(LIB_EXT)

all: $(TARGETS) Demo.class

libstructured_jvm_log_bridge.$(LIB_EXT): structured_jvm_log_bridge.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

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
	      -cp . Demo > /tmp/sjlb_out.txt 2>&1 \
	  || { cat /tmp/sjlb_out.txt; echo "FAIL: structured-jvm-log-bridge (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/sjlb_out.txt \
	  && grep -q "STRUCTURED-JVM-LOG-BRIDGE" /tmp/sjlb_out.txt \
	  && echo "PASS: structured-jvm-log-bridge" \
	  || { cat /tmp/sjlb_out.txt; echo "FAIL: structured-jvm-log-bridge"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class
