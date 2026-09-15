include ../../common.mk

TARGETS = libsuspend_immunity.dylib

all: $(TARGETS) Demo.class

libsuspend_immunity.dylib: suspend_immunity.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libsuspend_immunity.dylib Demo.class
	@echo "=== suspend-immunity: SuspendThreadHandshake::do_thread vtable patch ==="
	java -agentpath:$(CURDIR)/libsuspend_immunity.dylib -cp . Demo 2>&1

check: libsuspend_immunity.dylib Demo.class
	@java -agentpath:$(CURDIR)/libsuspend_immunity.dylib -cp . Demo 2>&1 \
	  | tee /tmp/suspend_immunity_out.txt | grep -q "DEMO-PASS" \
	  && grep -q "dropped SuspendThreadHandshake" /tmp/suspend_immunity_out.txt \
	  && echo "PASS: suspend-immunity" \
	  || { echo "FAIL: suspend-immunity"; exit 1; }

clean:
	rm -f $(TARGETS) Demo*.class