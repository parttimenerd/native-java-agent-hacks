include ../common.mk

TARGETS = libmethod_call_counter.$(LIB_EXT)

AGENT = -agentpath:$(CURDIR)/libmethod_call_counter.$(LIB_EXT)=method=Demo.work1,method=Demo.work2

all: $(TARGETS) Demo.class

libmethod_call_counter.$(LIB_EXT): method_call_counter.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: $(TARGETS) Demo.class
	@echo "=== method-call-counter: _i2i_entry counting-forwarder stubs ==="
	java $(AGENT) -cp . Demo 2>&1

check: $(TARGETS) Demo.class
	@java $(AGENT) -cp . Demo > /tmp/mcc_out.txt 2>&1 \
	  || { cat /tmp/mcc_out.txt; echo "FAIL: method-call-counter (demo exit)"; exit 1; }
	@if grep -q "SKIP-ARCH" /tmp/mcc_out.txt; then \
	  echo "PASS: method-call-counter (skipped: unsupported arch)"; exit 0; fi
	@grep -q "DEMO-PASS" /tmp/mcc_out.txt \
	  && grep -q "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" /tmp/mcc_out.txt \
	  && echo "PASS: method-call-counter" \
	  || { cat /tmp/mcc_out.txt; echo "FAIL: method-call-counter"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class
