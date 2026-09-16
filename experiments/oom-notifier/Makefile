include ../../common.mk

TARGETS = liboom_notifier.$(LIB_EXT)

all: $(TARGETS) Demo.class

liboom_notifier.$(LIB_EXT): oom_notifier.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: liboom_notifier.$(LIB_EXT) Demo.class
	@echo "=== oom-notifier: JVMTI Exception starter ==="
	java -Xmx64m -agentpath:$(CURDIR)/liboom_notifier.$(LIB_EXT) -cp . Demo 2>&1

check: liboom_notifier.$(LIB_EXT) Demo.class
	@java -Xmx64m -agentpath:$(CURDIR)/liboom_notifier.$(LIB_EXT) -cp . Demo > /tmp/oom_notifier_out.txt 2>&1 \
	  || { cat /tmp/oom_notifier_out.txt; echo "FAIL: oom-notifier (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/oom_notifier_out.txt \
	  && grep -q "OOM-NOTIFIER count=" /tmp/oom_notifier_out.txt \
	  && echo "PASS: oom-notifier" \
	  || { cat /tmp/oom_notifier_out.txt; echo "FAIL: oom-notifier"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class